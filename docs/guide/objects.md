# Objects {#objects}

An object is immutable bytes named by their SHA-256, in the node's domain. A hosted system writes
one through `dagda::Context::Objects::write` at the durability level it needs, reads it from any
node through `read`, and lets the collector free it once nothing refers to it.

## Where an object lives

Each object has a *replication set*: its first `replication` owners (3 by default) by capacity
placement over every node the roster knows that hosts extents, dead ones included. A write goes to
the members present, this node first, and its evidence names every member and what became of its
copy. The level decides when the write answers:

- `ephemeral`: at once, the bytes held in memory and queued for the store's ordinary write. Best
  effort: it may be lost, and nothing is said of any disk;
- `persisted`: once one copy is on a disk, this node's first;
- `replicated`: once a majority of the set has it on disk, dead members counted;
- `durable`: once every member present has it, the dead ones following when they return.

`durable` waits for more copies than `replicated` only while the members are in reach. It counts
the members this node sees, so a node cut off from every other meets it with one copy, on its own
disk. `replicated` counts the whole set, the dead included, and cannot be met without a majority
of it. A host that promises its client a write survives the loss of a node asks for `replicated`.

A write that answers before every member holds a copy leaves the rest to the store, not to the
caller.

`replication` is `DistributedStoreOptions::replication`, read when the store is made: a node takes
a new value at its restart, and every node is given the same one. Raised, each node copies what it
holds to the owners that now lack it, in repair's own time; lowered, a node drops a copy it no
longer keeps only once the keepers are known to hold theirs. A set is never larger than the nodes
there are. While the nodes differ, as in a restart one at a time, each works to its own number:
restart them all before relying on the new count.

The evidence's `met` says the level holds, and nothing less: for `replicated`, `acknowledged()` has
reached `sought`, a majority of the set. A *deferred* write (`WriteOptions::deferred`, made durable by
a later `tickets().wait`) that could get no further copy promptly ends short. It is still made durable
at what landed, and the rest is owed, as below, but it is not met. `landed_durable` says every copy
that landed is on disk.

`acknowledged()` is the number of disks that hold the copy, at every level and whether or not the
level was met. A host that answers its own client on durability answers on `met` at `replicated`. At
`durable`, `met` says every member present holds the copy, which may be this node alone, so the host
reads `acknowledged()` as well and promises no more than it says.

## Seals under each key

Every object, every heads file and frame, and every one of the node's own ledgers is sealed with
AES-256-GCM under a fresh random 12-byte nonce, under one of the node's two root keys: the domain's
storage key for what any member may read, the node-local key for what is this node's alone. Such a
key takes about 2^32 seals before two nonces are likely to meet. A node counts them, since it
opened, in its status: `dagda.keys.domain.seals` and `dagda.keys.node_local.seals`. The count is
kept on the key object, so a host that seals with a `StorageKey` of its own counts on that one. An
acceptor store's frames are under keys drawn per file, and count in its own figures.

## What a read that brings nothing means

`ReadResult::end` says why. `not_found` is every node online that might hold the object saying it
does not, so asking again will not help; `unavailable` is that nothing which answered could settle
it now: a peer failed or was busy, or every peer is down.

A cluster of one has no peer to ask. A host that configures a node with no peers to join sets
`DistributedStoreOptions::founder`, and while that node has never met another, what it does not
hold is `not_found`. Without `founder` the read is `unavailable`, since a node that has yet to meet
its peers looks the same. Once a peer has joined, its silence is never read as an absence, across
restarts too, until an operator retires it and its record is gone.

## Copies owed and counted

A write that ends with a member of its set holding no copy, because the member was down, cut off,
or failed its put, while a copy landed somewhere, records the object in this node's *owed copies*
before it answers. The record is on disk under the node-local key, so it survives a restart. A
thread of its own reads what is owed when a node joins or comes back, and every `owed_retry` (30 s)
otherwise, but not at the write itself, whose own copies may still be on their way. It gives each peer's
part to a lane, a thread for that peer alone, so a peer that does not answer holds back nothing owed to
another. A lane copies the object to its peer if the peer says it lacks it, and the debt is forgotten
once every member of the set holds it, or once it is gone everywhere (deleted). The set is worked out when
the debt is paid, so a set that changed in the meantime is the one served.

A member that does not say whether it holds the object (no answer, or a refusal) is sent nothing and stays
owed. A refusal is an answer, and the lane goes on to the next object. No answer ends that part of the lane
(the CONTROL objects, the DATA objects or the claims), and the next pass begins after the object that was
not answered for. A peer whose lane met silence is asked again when it comes back or at the next
`owed_retry`, not by the passes in between.

Absence never ends a debt, however long. Dannan forgets a node away for longer than
`dannan::NodeConfig::forget_after` (30 days), but it is still a member (`dannan::Nodes::members`): while one
is unheard of, a debt whose set is short of the copies kept stays, and so does every CONTROL debt that
member could be owed. The same holds for a member stood down or drained, which may come back. A member that
will never return is retired by the operator (`dannan::Nodes::retire`, on each node): it is then in no
replication set, its place goes to the next node, and nothing is owed to it. A node
whose identity is reset comes back as a new member, and its old identity is owed nothing either. What is written, offered or
claimed while a member is forgotten is owed to it too. "Every node known", below, is meant so: the retired are
left out, and the members forgotten are counted.

A node whose store is still opening is known and takes no copies yet. It has said, in its first record, that it
will hold DATA (`NodeOptions::server.hosts_extents`), so it is waited for in the same way: a debt whose set is short stays,
and a short write made meanwhile is owed, until it has opened and holds its copy. A member that hosts no DATA, or
runs Dannan alone, is owed none.

So an object written on a node alone, at any level, reaches its peers when they return, and can be
read after its writer goes down. A hosted system needs no inventory of its own for this, and must
not register a `ReachabilityProvider` to get it: that provider is the node owner's, one per domain.
Dagda always runs the collector, over the owner's provider unioned with its own, which answers
what the register spaces open on the node name (see registers.md); no hosted system runs one.

A copy lost later, with its disk, is another matter. The node itself fetches back an object it has
claimed and lost. To other nodes, repair sends the DATA and CONTROL that the owner's provider or an
open space names. On a node with no provider registered it sends everything held, except what was
claimed there and has been released since (background-work.md, "What repair copies").

A copy that one node brings to another has its claims there too. Placed by a write, prompt replication or repair, it
is claimed after it lands, from the claims of the node that sent it, and that is owed until it is done. Fetched to be
kept, by repair, `ensure_local` or a read, it takes the claims of the member that served it before it is stored; if they
cannot be had, the copy is not stored and `ensure_local` says so. So each copy goes when its claims are released, whichever
node it came to and however. registers.md has the rules, under "What a member that was away is owed".

It frees an object only after its node has seen it unreferenced and unclaimed for
`NodeOptions::garbage_grace`, 30 days unless the host sets it. Set it no shorter than the longest time
a node may be away or cut off. A node counts what a head names from the moment it accepts the head,
whether or not the claims have arrived: a sweep already running sees the change before its next delete
and stops there. What it cannot count is a head that has not reached it. So an object that nothing has
named for longer than the grace may be gone from some nodes, or from all, by the time a new head that
names it arrives. Name an object you have just written, one you have retained with `claims().retain`
and got back as held, or one that a current head still names. An object retained and returned in
`unheld` must be written again before it is named.

Each of these starts the object's grace again on the node that says yes: a write of bytes it already
holds, a claim, and a head it accepts whose changed keys hold the object. For a packed
object the new time is on the disk before the answer; for one in a file of its own, a power loss just
after may lose it. A node that cannot set it does not say yes: the write fails, or the object is answered as not
held. A key written again with the same object counts as changed.

**Put under the hold of the operation that will name the object.** The grace counts from the write, and a member cut off
for longer than the grace could free its copy before the head that names it arrives. A put that takes the hold of
`Heads::hold` leaves a claim with the bytes on every holder its evidence counts, for the hold's space and number:
`Objects::write`, `Control::put` and `Control::offer` each have that form. Copies still owed when the call returns are
sent with the claim too.

- One hold is one number, taken at its first put. Taking it waits on the state device, on your thread and inside your
  deadline. One hold may serve several threads.
- Hand the hold to the commit that names the objects, and that commit's own head closes the number. Hand it a share and
  the number stays open until the last share goes. A long hold keeps more than it needs, never less.
- `put_closed` in an answer means that a holder has seen this number closed. The object is not claimed there: put it
  again under a new hold.
- With no number to be had nothing is sent, and `why` says so.
- A put without a hold has the grace and no more, and two things can still take a copy of it before a commit names the
  object. A delete of the same object, sent before the put, may reach a member after it. And a copy owed to a member that
  was away may be forgotten when the writer restarts, if that member has yet to hear that the object's older claims are
  over. The commit that names the object is then refused by name, or the copies are paid back to the full count; it is
  never accepted silently short. So after such a refusal put the object again, and commit again.

**A commit that brings in an object nobody present has is refused, and says which.** For each DATA or CONTROL object that
a commit names and its parent did not, a node present must hold the object, or the commit is not made: the refusal
carries the first eight ids and how many more there are. Put the objects again and commit again. An object that the parent
already named is not looked for, since its holder may be away, so a commit that keeps it is made. A host with its own map
says which are new in `heads::Introduced::brought`, CONTROL as well as DATA; one that it names and leaves out there is
not checked.

`Context::Objects::copies` says how far an object has got. It asks every hosting node present at
once, within the caller's deadline, and answers:

- `holders` and `held`: who holds it, this node included;
- `wanted`: the copies the store keeps, the size of its replication set;
- `unanswered`: nodes present that did not answer in time;
- `absent`: members of its set that are not present, so were not asked;
- `owed`: whether this node still owes copies of it.

```cpp
const auto count = context.objects().copies(id, std::chrono::seconds(5));
if (count.held < count.wanted && !count.absent.empty()) {
  // Short because members are down: this node pays the debt when they return.
}
```

**A node-local space names no objects.** Its commits claim nothing in the ledger the node shares with its
peers, so nothing would keep an object that one of its values names. A commit that names a DATA or a
CONTROL object afresh is refused, and says which, even when this node holds the object. Put the bytes in
the value, or name the object from a space every node holds.

### CONTROL objects (contract version 8)

CONTROL objects are owed the same way. `Context::Control::offer` that reaches fewer than every node
known, and `Context::Claims::retain(control, ...)` of scope `everywhere` or `every_node` that claims
on fewer nodes than it seeks, record the rest in the same journal before they return. The same
thread pays it as nodes come back: the object offered to every node known, and the claim made under
the same dot and writer until as many nodes hold it as the scope sought. A claim of scope `here`
owes nothing.

When this node no longer holds an object it owes, each pass asks every node present for it, all at
once, and pays the debt from the copy that comes back. The debt is forgotten only when every other
node known has answered that it does not hold the object. A node that is silent, refuses, cannot
read its copy or is away has not answered so, and the debt stays. An object the collector removes
here is gone by right, and its debts go with it.

Repair, when it finds a claim whose CONTROL object is not here, asks the peers for it one
after another, all of them within `RepairOptions::control_fetch` together, and then goes on.

An offer is bounded by its caller (contract version 9): `offer(ids, deadline)`, or its asynchronous
form with an executor, asks every node present at once and ends by the deadline. The result names
who still lacks the objects: `given_up`, the present nodes that had not taken every one by then, and
`absent`, the nodes known but not present. Both are owed, and paid as above. `offer(ids)` without a
deadline is bounded by the store's `control_call` and `metadata_call` together.

A claim's deadline bounds the claim's work, not only its answer (contract version 9). When
`Claims::retain` of CONTROL objects is given a deadline, the store makes this node's claim first,
then asks the peers it needs side by side within what is left, and places no call once the deadline
has passed. `ClaimEvidence::given_up` names the present nodes that had not taken the claim by then,
and `owed` says the rest is owed under the same dot, paid as above.

A claim of DATA objects ends by its deadline in the same way. The nodes that may hold each object
are asked, then claimed on; one that does not answer leaves time for the others, is asked nothing
more by that claim, and is named in `given_up`. `unheld` names the objects no node claimed: with
`given_up` empty no node present holds them, otherwise one of the nodes named there may.

A read asks the holders one at a time, the best first. Given a deadline, it waits for a holder that
sends nothing only half of the time it had left when that holder was asked; then it asks the next
beside it, leaves the first call running, and takes the first good copy. A read that brings nothing
names in `ReadResult::given_up` the peers that had not answered. `Objects::ensure_local(id, options,
deadline)` puts a DATA object in this node's own pool in the same way, its deadline covering the
wait for room, the fetch and the write, and answers with `store::DataLocal`. `ensure_local(id)`
without a deadline is **deprecated**.

`Objects::put_here(id, data, frame, deadline)` and `Objects::put_deferred_here(id, data, frame, deadline)`
hold one deadline across this node's admission and, on a node that hosts no extents or cannot take the
object, the put elsewhere (contract version 9). `put_here` answers false when no copy is known to have
landed by then; a copy still on its way may land later. `put_deferred_here` answers with the evidence,
each copy still awaited named in it. The forms without a deadline are **deprecated**.

Fetching a CONTROL object this node lacks ends by its caller's deadline too (contract version 9).
`Control::ensure_local(id, deadline)`, or its asynchronous form, asks every peer present at once,
keeps the first copy that checks against its id, and answers by the deadline. `ControlLocal` says
whether it is held, names the peers asked and, when it is not held, those that had not answered in
time. Already held here, it answers held with no peer asked. `ensure_local(id)` without a deadline
is bounded by the store's `metadata_call`.

`Context::Control::copies` counts a CONTROL object as `Objects::copies` counts a DATA one, with
`wanted` every node known, since an offer reaches each:

```cpp
const auto count = context.control().copies(id, std::chrono::seconds(5));
if (count.owed) {
  // Some node known lacks it or its claim: paid when that node returns.
}
```

A node older than 0.8.0 refuses an owed-copies journal that holds a frame of a CONTROL debt, paid or not.
From 0.8.5 on, those frames go once the last is paid, so let the node owe nothing, DATA or CONTROL,
before going back to such a version. Versions 0.8.0 to 0.8.4 left them in the journal for good: from
those, going back to one before 0.8.0 is not supported once a CONTROL debt has existed
(@ref upgrade "Upgrading a cluster").

## Finding what nothing names

The collector frees an object nothing names once its grace has run. A host that wants the space sooner
asks this node what it holds that no state refers to and no claim holds, and passes what it chooses to
the instant delete:

```cpp
dagda::UnreferencedQuery query;
query.limit = 4096;
for (;;) {
  const auto found = context.objects().unreferenced(query, std::chrono::seconds(30));
  if (!found.finished) break;  // found.why: ask again later
  std::vector<dagda::ObjectId> ids;
  for (const auto& object : found.page.items) ids.push_back(object.id);
  if (!ids.empty()) context.objects().remove(ids, {}, writer, std::chrono::seconds(30));
  if (found.page.complete()) break;
  query.after = found.page.next.after;
}
```

The list reads this node alone and deletes nothing. It is refused, `why` saying so, unless the node's
inventory is published, complete and current, as a delete reads it; a maintenance pass running refuses
it too. `older_than` defaults to the node's orphan grace, the longer of `garbage_grace` and the collector's
`retry_window`, and is never less than the retry window, since younger bytes may belong to a write whose
commit is still to come. The evidence carries the age used. An object with a retirement pending is left out:
it has its own deadline. With no owner registered, only objects once claimed here and since released are listed.

Each page walks every id the node holds, so ask for large pages (4096 at most). The delete checks claims and
the inventory again, but not the age: do not pass it an object you are writing again. On a node with no owner
registered and no register space open the delete reads no inventory: a copy goes when it was claimed there and every
claim is released, and one never claimed there answers `kept_referenced`.

An answer of `kept_by_claim` lists the claims that keep the copy. Those in `claims` name no space, and a later delete
whose `observed` covers them ends them. Those in `named` say which space, whose claim and whether a commit's or a
put's; no delete ends one, so do not pass them back: they go when the space's own heads no longer need them.

### A name held only in an agreement register

The collector reads claims and the inventories of Dagda's own register and head spaces. A value in a Dannan
agreement register is opaque bytes to it, even when its acceptor state is kept in Dagda's `DurableStore`, so
an object an agreement register names is not referenced as far as the collector can tell. Until the host can
answer for an agreement space itself (planned), an object named from an agreement register must
also be named from a Dagda register or head space, or be held claimed for as long as it is named.

The case that bites now: release every claim on an object that only an agreement register still names, and
once its grace has run the object is freed while the register still names it. Release the claim only after
the agreement change that stops naming the object has committed.

## Waiting for room on a busy node

A node admits DATA work against its credit and its device slots. A peer's read or write of DATA
(`get_object`, `get_objects`, `put_object`, `remove_objects`) waits for them at most
`StorageServerOptions::data_wait`, 120 s by default, and is then refused `503 storage_busy`, try
later; a node stopping answers `503 stopping`. The request carries no deadline of its own, so this
is the server's, set inside the asker's `call_no_progress` (300 s) so the refusal reaches the asker
before it gives up the call. Credit goes to each class's waiters in the order they came, a higher class
first: a request that needs more than is free holds back later, smaller work of its class (a
try-once included) until it fits, so it is served when room is made rather than passed over while
smaller work comes and goes. A waiter at the head of the queue that reaches its `data_wait` leaves
it, and the next is served at once; `DataResourceStats::head_expiries` counts those.
Repair retries a refused fetch on its backoff and a read asks the next holder. Repair's store of an
object it fetched waits at most `DistributedStoreOptions::data_wait`, and the object is tried again
when it passes. Work of the node's own with no caller deadline (prompt copies, a read or write
with none) still waits under the arbiter's no-progress window, which any release restarts.

A read of an object also needs room for one extent in its class of the node's memory. It asks for
that before it takes a place at the disk, and waits in one turn until memory is released, its
deadline passes or it is cancelled (`ReadOptions::cancelled` needs only to be set). With no deadline
a foreground read waits at most `call_no_progress` and any other `control_call`. When the class can
never hold an extent, the read is refused at once with `ReadEnd::no_memory`: asking again is no use
until the node's memory budget is changed. [Background work](background-work.md) names the figures.
