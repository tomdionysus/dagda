# Dagda principles and laws

These principles and laws govern every part of Dagda: the store a node keeps, the head spaces, registers and
leases it holds, the contract a hosted system holds of it, and the tools that move a node's state. They define
the conceptual boundary of the library and the priority contract every component must preserve. They are
constraints on design and implementation, not performance aspirations.

Behind all of them is one principle in two halves. Dagda is built for the people who use and run the systems on
it: their work is never kept waiting on Dagda's own. And it is built to an elite standard of engineering
practice: it recovers by itself, proves what it claims, and is bounded in every resource and every wait. A
hosted system is how those people reach Dagda; whatever its caller is waiting for, Dagda treats as a person
waiting.

The four scheduling laws and five self-healing disciplines keep the numbers and order every project in the
stack cites them by, so "law 2" or "discipline 5" means the same thing in Dagda as in Dannan, Macha or Ilmarinen.
Each change that touches scheduling, admission, priority, retry or recovery says which law it serves and which
discipline it follows.

## Conceptual principles

### Dagda is a store, and a library

Dagda keeps state for the systems hosted on Dannan: immutable objects, head spaces that change, registers and
leases. It is a library those systems link, not a service with users of its own: it has no accounts, no
interface and no product policy. Every feature it gains is one a hosted system needs, in general form; none is
added because one hosted system has it, and none is shaped around one hosted system's domain.

### The caller decides policy

Dagda refuses or restricts only where an invariant requires it: correctness, a merge every node must make
alike, the wire, authentication, durability it has acknowledged, or another node's safety. Everything else that
limits what a caller can do is an option the caller sets, with a permissive default; one hosted system's guard is
that system's option, never Dagda's default. Dagda never silently changes what a caller asked for: it takes the
value as given or refuses, saying why. A bound on what a peer or a disk hands Dagda is an invariant; the same
bound applied to what the caller chose is not. "If it needs to be secure, give options for it to be secure."

### Authority and evidence

A hosted system owns its meaning: what its records say, who may do what, and what its users see. Dagda owns
what it was given: which objects exist and how many copies hold them, which heads a space has and how they merge,
who holds a lease and at which epoch. It answers with evidence, never a bare yes: which nodes hold a write, which
head a read stood on, what a delete removed and what kept a copy. A read that finds nothing succeeds empty;
failure means the operation could not happen, and says why.

### Control, data and cache are distinct

Dagda separates control (membership, health, readiness, its head spaces' coordination), immutable object DATA,
and optional, non-authoritative CACHE. Every component preserves this distinction in its own behaviour:

- control and status remain responsive independently of bulk object transfer, repair and collection;
- DATA is read from the holders placement names, checked against its id;
- cached state is an optimisation, never proof that an object exists, that a head is current, or that a lease
  stands.

### A call has one owner

Every call through the contract has an owner, an executor its completion is posted to (never run inline), and a
deadline. Nothing waits without one. Work a call starts belongs to it until it answers or its deadline does; a
call answered late says that the work may yet land, so the caller can ask again harmlessly.

### Work is bounded and event-driven

Demand, resource availability, completion, queue transitions and pressure thresholds wake work through events.
Polling, artificial quiet periods and unbounded hidden work are not substitutes for explicit ownership and
bounded state transitions.

Retries, buffering, recovery, queues and caches must be bounded. Failure and degraded states must be visible and
actionable rather than becoming indefinite waiting.

### Compatibility is explicit

The contract is versioned. A hosted system says which version it was built against, and a node serves every
version from the frozen one to its own, exactly, or refuses. A form kept for one hosted system's compatibility
(Macha's, above all) is deliberate, named and tested, and must not silently weaken a guarantee, a durability
level or the priority contract for any other.

## The classes of work

- **Control** is health, membership, readiness, the coordination of head spaces, cancellation and shutdown, and
  the bounded control work needed to admit a caller's request. It must stay answerable whatever else is
  happening, because it is how the cluster, the hosted systems and the operator find out anything at all.
- **Foreground** is a caller waiting now: a hosted system's read or write of an object, a register read or
  commit, a lease acquired, on behalf of somebody using that system. The bytes of an object are foreground work
  for as long as they flow, so a caller whose read is still draining is a caller present. Read-ahead for what a
  caller is consuming is foreground too.
- **A loader** is durable work a caller asked for that must finish but need not finish first: bulk writes, a
  publication's claims, write-behind's durable copies.
- **Speculative** work is everything nobody is waiting for: repair, garbage collection, rebalance, scrub, the
  held ledgers' verify, history truncation and compaction. Nobody waits for it, but it may not be starved
  without bound: an object below its copies, or a ledger that has not been verified, is owed progress (law 4).

Work has exactly one class, and every part of Dagda that admits, paces, schedules or measures work reads that one
class from Dannan's work classes, by the frame the work travels on. None keeps its own notion of which work is
which.

A request's class is the class of answering it; the work it starts has its own. A write is foreground until the
level its caller asked for is met, and the further copies it owes are speculative; a delete is answered as
foreground work, and what it leaves the collector frees later.

What work may wait on is said beside its class: by default control may wait on its own state device and locks,
never the DATA device or the network, and every other class on anything; work may allow itself less, never more.

## Scheduling laws

1. **Thou Shalt Not Make Control Wait.** Membership, health, readiness, head-space coordination, cancellation,
   shutdown and the bounded control work needed to admit a caller's request must never queue behind or execute
   inline with bulk data work. Control has independently reserved admission and execution capacity which lower
   classes never occupy. Shared physical capacity may be used work-conservingly only while an independent
   control submission credit and a bounded completion path remain available. Control's reservation is a floor,
   not a share of the foreground's: it is set aside first, and foreground priority operates within what remains.
   A node that serves objects perfectly while failing to answer its peers has broken this law, and they will
   record it as dead.
2. **Thou Shalt Not Make The Caller Wait. And no caller may be allowed to make another caller wait.** A hosted
   system's reads, writes, register commits and lease calls, and the control work required to serve them, have
   overwhelming priority. No repair, collection or bulk-load throughput improvement is acceptable if it
   introduces caller-visible delay, stalls or latency spikes. The second clause is not a footnote: protecting
   callers as a class against loader and speculative work is only half of the law. One caller must not be able
   to consume a shared resource to the point where another cannot start, so every per-caller resource needs a
   bound per caller as well as a node-wide one.
3. **Thou Shalt Not Make The Loader Wait, Unless It Would Make A Caller Wait.** In the absence of foreground
   contention, bulk writes and their claims must use the available storage, network, CPU and replication
   capacity. They may be paced for hard capacity, durability, bounded memory, fairness or genuine downstream
   throughput limits, but not by an artificial quiet period or the mere existence of other loader work. Its second
   clause makes it subordinate to law 2: loader work yields to a caller rather than negotiating with one.
4. **Thou Shalt Not Shoot Thyself In The Foot.** No operation, code path or subsystem may leave a node, a space
   or the cluster in a state it cannot recover from on its own. It is different in kind from the three above:
   laws 1-3 decide who goes first, this one decides what may not be done **at any priority**. It is a veto over
   all three and where it conflicts it wins, because a store that has destroyed itself serves no caller.

   "Non-recoverable" is deliberately broad, and means any of these:

   - it needs physical access to fix, which on a remote node means an outage lasting until somebody travels;
   - it needs manual state surgery, or an operator who knows an undocumented incantation;
   - it loses data that was already acknowledged: an object written at the level its caller asked for, a commit
     a majority confirmed, a lease a holder was told it holds;
   - it cannot be stopped or restarted cleanly, so the ordinary remedy is unavailable;
   - it degrades without bound and offers no path back - a loop that will not finish, a queue that will not
     drain, a budget that cannot admit one item.

   The last is the easiest to ship by accident and the hardest to see, because the component stays up and
   reports itself healthy the whole time.

   Its test: *if this goes wrong on the node furthest away, does it come back without me?* If the honest answer
   is no, it does not ship in that form.

These laws define priority, not polling. Caller demand, resource availability, durability completion, queue
transitions and pressure thresholds must wake or pace work through events.

They also define priority, not exclusion. The strict order is:

```text
control > foreground >> loader > speculative
```

Capacity is work-conserving where safe, but a lower class may have only a bounded amount of non-pre-emptible
work outstanding when a higher class arrives. The non-zero loader share must still prove continued progress under
sustained foreground work, and so must repair that is owed progress.

## Self-healing disciplines

Law 4 comes with five disciplines governing how a component behaves when something is wrong. They exist because
a system whose failures do not fail loudly produces outages that are only visible one at a time, each hiding the
next. They are cited by number like the laws.

1. **Re-derive, don't assert.** A check that fails against recorded evidence probes the ground truth and
   re-stamps the evidence. It never retries the stale assertion, and bookkeeping that could be cheaply re-derived
   is never trusted over the truth it records. (A holder repair would count is asked whether it holds the
   object, not trusted for having once held it.)
2. **One work-item policy.** Every retried unit of work has backoff, a failure budget, a parked state that is
   visible, and an operator action. No loop retries at a fixed interval, and no wait on another component lacks a
   deadline. "Not yet" must never silently become "forever".
3. **Recover by resolving.** Recovery paths do not throw on an inconsistency that has a deterministic resolution:
   they resolve it, log one line, record the outcome so the next start does not see it again, and count it. Only
   a genuinely fatal condition may refuse to start: for recovery, that is key mismatch or header corruption. A
   configuration the node cannot work with is a separate matter, refused at startup for the operator to correct.
   A component that stays up with a counter to read beats one that exits correctly.
4. **Compact history out of the hot path.** The size of live state is a function of what is live, not of its
   history. Retirement history and resolved conflicts belong in separately compacted structures, so that read,
   merge, replay and transfer cost scales with what is held rather than with its past. (This one bites hardest in
   head spaces: a head's history is truncated, and a register's tombstones and a lease's are swept after their
   window.)
5. **A bound smaller than one unit of its own work is not a bound.** A cache whose eviction policy can evict
   everything a running operation needs to make progress converts a linear operation into a quadratic one,
   silently. The same holds for any budget: if it cannot admit one item, it does not degrade gracefully, it fails
   superlinearly and without a log line. Prefer a bound derived from the observed unit size over a byte count
   chosen when the unit was smaller, make a budget that cannot admit one item a visible error at startup, and
   count pinned or exempt entries against the budget rather than reporting a capacity the caller cannot actually
   use. (Repair's window is at least one extent and stays under the transfer pool's bound less four extents.)

## Non-bypassable end-to-end invariant

Classification at the contract's boundary is necessary but insufficient. Priority must accompany a request
through every resource it can wait for or occupy:

```text
caller -> Context -> admission -> executor -> lock -> buffer/byte credit -> CPU work
       -> physical I/O -> Dannan's routes -> a peer's admission -> its I/O -> the reply
```

No function called from bounded work may hide an unbounded subordinate operation. A lower-priority operation may
not hold a shared lock, executor slot, buffer reservation, network allowance or object claim while waiting for
slow work if doing so can block control or foreground progress.

Priority inversion is a correctness failure, not merely a poor benchmark. Repair, collection, rebalance, scrub,
the verify and diagnostics must not delay a caller's read, write, commit or lease call.

These are software scheduling invariants, not a promise that failed hardware or an unavailable peer has zero
latency. When a required resource is unavailable, the higher class must complete from already-published state
where its contract permits or fail/degrade within an explicit boundary. It must never wait indefinitely while
lower-priority work continues against the same resource.

## Review gates

Any material change is reviewed against these questions, beside the gates in `CONTRIBUTING.md`.

- Can control, cancellation, shutdown or error recovery become queued behind object transfer, repair,
  collection, diagnostics or speculative work? (Law 1.)
- Can a caller's read, write, commit or lease call wait for unrelated bookkeeping, caching, repair or another
  caller's work? (Law 2.)
- Is loader work held back by anything other than a caller or a genuine hard limit? (Law 3.)
- Can repair that is owed progress be starved? (Law 4.)
- If this goes wrong where nobody can reach it, does it come back on its own? Can an acknowledged write, commit
  or lease be lost? (Law 4.)
- Is any retry, queue, buffer, cache, recovery loop or in-flight call unbounded, or bounded below one unit of its
  own work? (Disciplines 2 and 5.)
- Is polling being introduced where an event or owned state transition exists?
- Is cached or local state being mistaken for what the cluster holds?
- Does a refusal or a fixed value limit a caller where no invariant requires it? Is a caller's value silently
  changed? (The caller decides policy.)
- Does a compatibility path silently change a guarantee, a durability level or the priority contract?

If any answer is uncertain, add characterization or regression coverage before changing the mechanism.
