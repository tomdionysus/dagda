# Registers {#registers}

A register space is a replicated map from string keys to small records, which every node
holding it can write and read, and which all of them settle to the same contents without a
leader. It is what a hosted system keeps its records in when they are keyed, small and
last-writer-wins: user records, sessions, retained messages, signing keys.

Dagda ships the register map (`dagda::heads::RegisterMap`) as its own owner of a head space,
so a hosted system opens one through `Context::registers()` rather than writing a codec, a
merge and a mutation of its own. This guide explains what a register is, the order its
versions take and why, how a write is made conditional, and how a host reads the space at
one head and follows it from there. Every code fragment below is quoted from
`examples/registers.cpp`, which is built and run with the tests.

## A register space

A head space is replicated state that changes: each node holds the space's heads, a commit
makes a new head, and two heads made concurrently on different nodes are folded by the
space's merge into one. A register space is a head space whose state is a map of key to
register, kept as a tree whose leaves hold the registers.

A register (`heads::Register`) is either a value or a tombstone, with:

- `value`: opaque bytes, at most 64 KiB (`RegisterMap::value_max_bytes`);
- `refs`: the ids of objects the register names, at most 4,096 (`RegisterMap::refs_max`);
- `stamp` and `node`: its version, the order described next;
- `expires_ns`: an optional expiry, in wall nanoseconds;
- `written_ns`: the wall time of the commit that wrote it.

A value larger than the bound belongs in an object, named in `refs`. The commit that writes
a register claims the objects it names, and the space tells the collector which objects its
current head names, so an object is freed once no register names it any more. The owner
tracks nothing.

Dagda always runs the collector, and no hosted system runs its own. The register spaces open on
a node feed it through the node's own reachability provider, whether or not the node owner has
registered one; with an owner, the collector keeps what either names. What a register names
stays, with the nodes of the space's tree; while a space holds more than one head, what each
names stays and no claim its authors wrote is released. While any register space is open on a node, no claim made
there under a node's own id is released either, nor one under an author that another open space lists as well: a claim
does not say which space made it (stores 0.5.0 wrote have such claims). Nor is one under a peer's author until this
node has learnt that the author is a space's own. It learns that from a commit of the peer's that it reads as a head,
or that a merge it reads as a head joined, beside the head before it; what it does not hold of these it asks the peers
for, at every pass until one gives it; and, in a `keep_both` space, from any
register the peer has standing. What it has learnt it keeps in the space's directory, over a restart. An author it has
not learnt, whose node stays quiet, keeps its released claims, and so the objects they hold, with no limit on the time:
in a `later_write_wins` space where that commit is neither the head nor joined by it, or no peer holds the head before it, and in a
`keep_both` space where no register of the author's stands. They go once the author commits again and this node reads
that commit as the head. One look for authors goes through 32 commits, the heads among them. Where merges join more,
those past the 32 prove nothing, the objects stay all the same, and Status names the spaces in
`dagda.gc.merges_past_bound`, empty when there are none. A space of the host's own that declares its values say all
they reference (`HeadFields::values_say_references`) feeds the collector in the same way, by its tree and by what its head names
beside it, which the owner's codec must list in full (`HeadFields::named_data`, `named_control`). A commit that
would write a value which cannot say all is refused there, but a merge may bring one from a node that had not yet
heard of the declaration. While it stands, no claim of that space is released, and Status names the space and the
value's key in `dagda.gc.values_unsaid`; write the value again and collection goes on. Its values name no writer, so
this node asks each member it can reach which of the space's authors are that member's own, keeps the answers over a
restart, and asks again while one is not known. A member answers for itself alone: what one released stays on the
others until it has been asked once, and for good where it left before that or its author record was lost. A member
of a build before 0.9.0 does not know the question. With no owner registered, the DATA
and CONTROL sweeps free only an object claimed on this node whose claims are all released, never one this
node never claimed. With an owner, the tree nodes of a head the space
has superseded go once the grace has run, so a read of an old head (`get_at`) may find its
nodes gone. A node starts with no register spaces after a restart, and a node that
only stores may never open one. With no register space open and no owner registered, the claims on this node decide
alone: an object claimed here whose claims are all released goes once the grace has run, and an instant delete removes
it at once; no claim is released by the collector itself until a space is open. One case to know: a node that is away
while an object is named again holds only the released claim, so it frees its copy, and repair restores it from
the nodes that hold the new claim.

### When a CONTROL object goes sooner {#registers_sooner}

A CONTROL object that was claimed on this node, whose claims are all released and that nothing in this node's state names,
does not wait for the grace (`NodeOptions::garbage_grace`, 30 days unless set). Once it has gone unreferenced for the
collector's retry window (`CollectorOptions::retry_window`), the collector asks every other member that is not retired, and
every other node present, whether anything there keeps it: a claim, a reader's hold, a put within the grace, or the
inventory it last published. It goes when each of them says that nothing does. A node deletes its own copy only.

It waits for the whole grace when any one of them:

- is not present, or does not answer in time;
- cannot tell: its inventory is not published, not whole or behind its state, or it has neither an owner registered nor a
  register space open, and so may hold on disk a head that it has not opened;
- runs a build before 0.9.0, or runs Dannan without Dagda, and so does not know the question;
- counts a member that was not asked.

This holds back collection only, and never a write. Three kinds of object always wait for the grace: one that no claim here
ever named, one that this node's host put again within the grace, and any DATA object. A member that none of those asked
knows of cannot be asked for.

### Holding what a reader or a writer uses {#registers_holds}

Between its reads and its commit an operation uses objects that no head may name: bytes it has just put, or what a
head named until another commit replaced it. `Context::heads().hold(space, view)` opens a hold on the head `view` is of. Until
its last share goes, this node keeps all that head names and every id added with `add()`. Add an id before putting or fetching its
object; an id `add()` returns was already going, so put or fetch that object again without asking whether it is here. A
hold is refused once that head stands here no longer: read again. Give the hold to `mutate` or `mutate_delta` as the
last argument, and the commit keeps a share until it has landed or can no longer land, even after its caller's deadline.
Everything put under one hold carries one number of this node's, `number()`, given at the first put. It closes when the
last share goes, and the space's next head made here says so. A caller that puts nothing after its commit should move its only share into the
call: that commit's own head then says the number closed.
A hold is in this node's memory only: other nodes are not told of it, and a restart ends it. Let it go when the operation ends,
because what it holds is not collected here meanwhile.

### What a member that was away is owed {#registers_claims_owed}

A commit makes its claims on this node first, durably. Then it marks every other member behind, in a sealed record
beside the claims ledger, and that too is durable before the commit is answered. The claims are made on the other
members after that. One that has taken them all has its mark removed; one that was away, or did not answer, keeps its
mark, over a restart of this node. When it is back, this node walks its own claims ledger for it, asks which of the
objects it holds, and claims those there. The walk goes in steps, goes on from its last step after a restart, and
removes the mark at its end. A commit made during a walk is claimed on the member directly, and if that fails a second
walk follows the first. So a member away for a month costs a mark, whatever is written meanwhile, and stops no commit.

A claim on an object that this node does not hold is not in its ledger, so those are kept in the record one by one,
until every marked member has them. At most 262144 are kept. A commit that would pass that is refused, nothing of it
accepted, with a reason that says the record is full; it takes a member that runs a store and stays away, and that many
such claims. The member's return, or its retirement, frees them.

A copy this node places on another member, by a write, prompt replication or repair, carries this node's claims on the
object: the member is marked before the copy goes. A copy this node sends of its own accord, as repair does, takes the
claims with it in the same message, and the member judges them first: where every one is over there, the copy is not
stored and nothing more is owed. After a host's own write, which is stored whatever older claims say, the claims are
made once it has landed. So a member that joins later, and was owed nothing, does not keep a copy that no claim lets go of. A member that does
not answer holds back no other: each has its own lane. If the claims cannot be made then, or more copies than
`StoreOptions::placed_claims` wait for theirs, the member is walked.

A copy this node fetches to keep, by repair, `ensure_local` or a read, takes the claims of the member that served it:
they are asked for and recorded here before the copy is stored, so no crash leaves the copy without them. A copy kept
from this node's cache has no such member, and takes the claims of every member present that answers. When nobody
answers, the copy is not stored; repair tries again. A claim that the serving member itself lacks is lacking here too.

The node's status names the members that may lack its claims, by id:

- `dagda.store.claims_behind`: those that are walked now, or will be when they are back. Empty means that every member
  has every claim this node made, except on a node's first start: there it is empty too until the first pass over what
  is owed, up to `StoreOptions::owed_retry` later, which marks every member and walks it.
- `dagda.store.claims_no_store`: those that run no Dagda. They hold no objects, keep nothing in the record, and are
  walked should they run one later.
- `dagda.store.claims_unknown`: those that are marked and that the node's roster does not name. A crash that lost a
  join leaves one, and so does one just after a retirement. It keeps nothing in the record, and is walked if it is heard of again.
- `dagda.store.claims_elsewhere` and `dagda.store.claims_elsewhere_bound`: how many claims on objects not held here are
  kept, and how many may be.

A claim is made again on a member that may have missed it, and that member judges it: one whose commit is past there,
and whose object nothing there names, is over, and neither it nor a copy is brought back. A delete can reach a member
before the heads that would say so. Each member therefore records the deletes it has seen, held there or not, until its
own listing of what its heads name covers them:

- `dagda.store.delete_records`: the objects with a delete recorded here.
- `dagda.store.delete_records_past_grace`: those kept for longer than the collection grace. Some that stay mean that a
  space they were claimed in is not listed on this node: not open here, not declared, or with a value that cannot say
  what it names.
- `dagda.store.delete_records_oldest_ms`: when the oldest was recorded, in Unix milliseconds; 0 with none.

The last two are as the collector's last look through all of them found them.

A claim an earlier version made names no space, only its author. Where the author is not known to be exactly one
space's own, nothing says whose claim it is, and the copy is kept:

- `dagda.store.claims_unplaced`: the copies here, untouched for longer than the collection grace, kept for that reason.
- `dagda.store.claims_unplaced_bytes`: their size.
- `dagda.store.claims_unplaced_oldest_ms`: when the one longest untouched was last written, in Unix milliseconds; 0 with
  none.

All three are as the collector's last look through all the claims found them.

### Whose word a claim is judged on {#registers_trust}

An author is taken as a space's own on what this node knows itself: the author file it keeps for the space, or a commit
here that shows it, checked against its hash. In a declared space it is also taken on a present member's word about the
authors that member made itself, over the authenticated session between the two nodes, and only for authors that the
heads here list. What was proved so is kept in a file sealed under this node's own key.

**An authenticated member is trusted on its own authors.** Nothing here checks that answer further. A member that lies,
and gives as one space's own an author that claims in another too, can make a claim look covered when it is not, and so
get a copy freed early. That gives it nothing new: a member can already delete any object. What keeps
such a node out is the cluster's admission, not this check.

A store that has no such record yet, as every store has at its first open on 0.9.0, marks every member once, since
nothing says which claims an earlier version lost.

A copy that lacks a claim is kept for longer than it need be, never freed too early: the collector frees only a copy
that was claimed on its node and whose claims are all released.

A host must not use the same identity both as an `ExternalIdentity` author and as the origin of
a claim it makes directly: the space's release clock covers its authors' claims, and a direct
claim under the same origin would be released with them.

The space records its options in every head (`heads::RegisterForm`: the stamp kind, the
tombstone policy and whether a tombstone wins). A node that opens the space with other
options is refused, saying what the head records and what it was opened with, so two nodes
can never apply different rules to one space.

## The order of a register's versions

Two registers for one key are ordered by `(stamp, node id)`, and the greater wins. The merge
of two heads is, per key, the greater register and nothing else: it reads no common
ancestor and nothing of the node that runs it. That is what lets every node that folds the
same two heads make the same commit, so the nodes reach one head however the heads reached
them. The node id breaks a tie between two nodes that stamped alike; one node never issues
the same stamp twice. Should equal versions with different bytes ever meet, the merge takes
the lexically greater bytes, so it stays deterministic, and counts a conflict.

A tombstone is a register like any other: a remove beats an older write and loses to a newer
one. A space can instead say that a tombstone wins (`RegisterForm::tombstone_wins`, only with
tombstones kept for good): a tombstone is then above every value of its key, and a removed
key is never written again.

### HLC stamps

A space opened through `Context::registers()` stamps by default with Dannan's hybrid logical
clock (`StampKind::hlc`), the node's `HlcClock`. An HLC stamp is 48 bits of wall milliseconds
and 16 of counter in one 64-bit integer: it compares as an integer, stays close to wall time
and never goes backwards. The order is then "the later write wins" as people mean it, as far
as the nodes' clocks agree, and causally later writes always win.

Every register one commit writes takes one stamp, the clock's `now()` kept above the highest
stamp the parent's map has ever carried. A write made after a node has seen a peer's write is
therefore above it, whatever the two wall clocks say.

A peer's stamp could be far in the future, and a register stamped there would win every
write for as long as it stood. So a peer's head is admitted when it is offered for
acceptance, by the highest stamp it carries, through `HlcClock::admit`: if the highest is
within the clock's `max_ahead` of this node's wall time, every stamp in the head is. A head
refused there (its stamp too far ahead, or this node's own clock out of bounds and unable to
judge) stays out of the head set and is tried again once a 30-second cooldown ends, by
maintenance with no event needed, until this node's wall passes its stamp. The admission is made at
acceptance, never in the merge, because it depends on this node's clock and the merge must
not.

A node whose own clock is out of bounds against its peers issues no stamps: `now()` throws
`ClockOutOfBounds`, and a commit is refused with that reason at once, never left waiting.

A space whose head carries a stamp more than `max_ahead` past this node's wall time (written while
a clock was set ahead) refuses every commit with `RegisterStampAhead`, whose `space()` and
`ahead()` say where and how far, and writes nothing: every peer would refuse the head it made.
This is not a `RegisterRefused`, which means the space was opened with other options. It clears
when real time passes the stamp, so every node's clock must be kept synchronised. A register map
serves one space. See @ref time "The problem is Time".

### Lamport stamps

The other stamp kind, `StampKind::lamport`, is a counter: each commit takes one more than the
highest stamp in its parent's map. It needs no clock and orders writes causally, but not by
time across nodes. It is the seam's stand-in for the tests and for a space with no clock; no
space is opened on it in a release.

### How many siblings an entry holds

In a `keep_both` space an entry holds one register for each author chain that wrote it without
seeing the others, so at most one per member in a split. A node refuses a blind write to an
unsettled entry, showing both, so its own writes never widen it. It grows past the member count
only when a node loses or restores its disk while the entry stays unsettled, which starts a new
chain: the node warns, once for each new width past the members (every roster member counts),
and the remedy is to settle the entry.

### Spaces founded before 0.9.0, and the reform

A space keeps the rule it was founded with. One founded before 0.9.0 is `later_write_wins`, and a
0.9.0 node opening it with the defaults serves it as it is. Its owner makes it keep both by name,
with `Context::Registers::reform()`: one commit that rewrites the head and no register. A write
made on the old form across the reform, by a node cut off before it, is kept at the heal as a
sibling marked `adopted`; nothing is judged by its stamp.

When the owner settles, replaces or removes a register that bears no dot (an adopted one, or one
the reform held), the entry keeps an answered mark for it, so an old-form head that still holds it
does not bring it back. A mark is never read, listed or counted; an entry keeps at most eight,
and they go once every holder's last reported head covers the reform. The cap of eight is
metadata whose overflow costs one extra settle, not a limit on a user: a register whose mark was
pushed out comes back as a sibling once more, and is never dropped. A space founded keep-both
never writes a mark. An entry removed while it
carries marks keeps its tombstone until then.

Every Dagda node advertises that it reads the keep-both form (`heads::forms_advert`). Founding a
keep-both space, and the reform, wait for every roster member to say so: a member showing a
Dagda advert without the word (an older Dagda, or one rolled back), or never heard, blocks; one
heard that runs no Dagda does not. While one blocks, the open's answer and the commit's carry
`form_not_read` naming the members, nothing is written, and the host retries once they are
upgraded and heard, or retired. The space is never founded as `later_write_wins` instead: a
host that wants the old rule asks for it by name. A space already keep-both is not undone by a
member that comes back on an older build.

A `converged` or `local` read of such a space, with no head on this node, finishes with no view
once every agreed member and every active peer has answered that it holds no head of it. It is
unfinished, and `HeadReadEvidence::why` names the members, while one is away or silent, has the
space in its state and has not opened it, or runs an older Dagda that has not opened it: any of
them may hold a write made alone. Such a read founds nothing.

## Tombstones and expiry

How long tombstones are kept is chosen per space (`heads::TombstonePolicy`):

- **A window**, 30 days by default (`register_tombstone_window`, Dannan's `forget_after`). A
  tombstone whose commit is older than the window is dropped by the next mutation that
  touches its leaf; the merge never drops one. A fold inside the window never revives a
  removed key. In a `later_write_wins` space, a node whose state is older than the window,
  after a long absence or from a backup, can revive a removed key, and nothing in Dagda
  refuses or warns: see @ref restore "Restoring a node". A `keep_both` space does not revive
  one: the node that removed the key had seen the old write's dot, so the merge knows that
  write as superseded, whatever its age. A write the remover never saw is concurrent with the
  remove, and is kept beside it for the owner to settle.

  In a `keep_both` space a tombstone past its window is dropped only once every holder of the
  space is known to have it: each member's last reported heads cover its commit. Nothing is
  dropped during a split, while any member is away, however long, or while a member whose state
  has the space has not opened it. A member on a Dagda older than the form holds the drops too;
  one that runs no Dagda, or runs it with `NodeOptions::heads` off and no head space in its
  state, does not. Retire a member before taking Dagda off it: a state put back later is an old
  copy that nobody waited for, and it can bring back a register removed after a reform, and a
  put the remover never saw without the tombstone beside it. A member that has gone for
  good holds every such drop until an operator retires it (`dannan::Nodes::retire()`, on each
  node that is left; see "A member that has gone for good keeps its place in the count", below). Status
  names the members holding the sweep back, `dagda.heads.<space>.sweep_held_by` (comma-separated
  node ids, empty when none), and how long it has been held, `sweep_held_ms`. The answered marks
  of a reform wait on the same members.
- **Never**: tombstones are kept for good. With `tombstone_wins` as well, a removed key is
  never written again: a put onto its tombstone is refused as a conflict.

A register may carry an expiry. Past it the key reads as absent, with no commit of its own,
and the next mutation that touches its leaf drops it. Expiry is judged on the node's wall
clock; `Context::Registers::now()` answers that clock in wall nanoseconds, so an owner can
compute the time left on the same clock that judges it. An expired register still names its
objects until it is dropped.

## Opening and writing

Both nodes open the space under one name with the same options, `Registers::defaults()`
(HLC stamps, a tombstone window, every node holding the space):

@snippet registers.cpp open

### How many spaces a node can open

Each space a node opens takes two of the node's Dannan adverts: its generation and its write
copies. Dannan caps a node at 64 adverts (`RecordLimits::max_adverts`), and the store uses about
four of its own, so about 29 spaces fit on a node, over every hosted system sharing it.

A space opened past that still opens, commits and converges: its peers are told of each commit
by notice. What they lose is the advert, so a peer that missed a notice learns of the newer
generation only at its next maintenance pass, not from the roster. Dagda says so three ways:

- `SpaceOpened::adverts_refused` is set, and `adverts_why` names the advert and gives Dannan's words.
- `HeadsEvidence::status` counts every refusal in `adverts_refused` and keeps the last in
  `advert_refused_why`. The same figures are published as `dagda.heads.<space>.adverts_refused`,
  `.advert_refused_why` and `.advert_warnings`, with `dagda.heads.spaces_advert_refused` for the node.
- The space's log warns once, then at most once a minute (`ExchangeOptions::advert_warn_interval`).

A host that needs more spaces than fit should put several keys in one space rather than open more.

A commit (`Registers::commit`) takes a list of `heads::RegisterOp`, puts and removes, and
applies them all or none. A put or a remove past the bounds (an empty key, a key past the
tree's key bound, a value past 64 KiB, more than 4,096 refs) throws `std::invalid_argument`
when the op is made, before anything is committed. The evidence (`RegisterEvidence`) carries
the mutation's evidence and, in `written`, each key's new version.

A read that finds nothing succeeds with no value; failure means the read could not happen,
and `why` says so.

@snippet registers.cpp commit

## Conditional writes

An op may name what it expects the key to hold (`heads::RegisterExpect`):

- `any()`: nothing, the default;
- `at(version)`: the key still holds the version read, as `written` or a read returned it;
- `absent()`: the key holds nothing live (never written, expired, or a tombstone, except in
  a space where tombstones win).

If the key holds anything else, the commit is refused and nothing is committed. The evidence
names the key in `conflict` and carries in `found` the register the key held (none when it
was absent), so the caller can decide again without another read:

@snippet registers.cpp conflict

The condition is checked against this node's view only. Two nodes can each pass the same
condition at once, and the merge then decides by the order: it keeps the greater register and
drops the other, though that one's commit finished and its condition held where it was made.
Nothing tells the node whose write went, short of reading the key again. It prevents a stale
overwrite through one node; it is not a lock. Anything that must be unique across the cluster belongs
on an agreement, not on a conditional write.

## Reading at the current view

`get`, `get_register` and `list` read the space's current view on this node: the newest head
it has decoded. A node holding the space reads its own copy, and asks a peer only for a tree
node that has not arrived yet.

- `get(space, key)` answers the live register: none for a key never written, a tombstone or
  an expired register.
- `get_register(space, key)` answers a tombstone too, with its `tombstone` flag set: the
  difference between "gone" and "never there".
- `list(space, prefix, from, operations)` answers a page of live registers under `prefix`,
  in key order, after the cursor `from`. Each key visited costs one of `operations`,
  tombstones and expired registers included though they are not answered, and the walk also
  stops at the call's deadline. A key whose greatest register is a tombstone with a live
  sibling is answered, the tombstone with its flag and its siblings: the key is unsettled,
  not absent, and a load from `list` or `list_at` sees what `changed` would carry. A page that stopped before the end carries `page.next`, the
  cursor to pass as `from` for the next page.

A remove writes a tombstone, which the two reads tell apart:

@snippet registers.cpp remove

## Reading at a named head

Every read's evidence names the head it read, `at` (a `heads::HeadIdentity`: a generation
and a hash). A host that loads its state from the space reads at one head, and must go on
reading at that head while the space moves on, or it would mix two heads' contents in one
load. `get_at`, `get_register_at` and `list_at` take the head to read at. They answer what
that head held, whatever has been committed since, for as long as this node holds the head;
a head it does not hold answers unfinished, saying so.

A head that is read is not kept for the reader. Once the space has moved on, this node may let go of
the head in the middle of a load that takes several pages, and the next page then answers
unfinished with `read_again` set, and a `why` that says so. Drop what was loaded, take the head as it is now, and load the
whole from there. Never go on at another head with the pages already read.

`read_again` is in every result of a read that takes a head: `get_at`, `get_register_at`, `list_at` and `changed` here, and
`lookup`, `list` and `changed` of `Context::heads()`. It is set when the head, or a node of its tree, could not be had and that head
has been replaced on this node. It is never an answer that a key is absent. Dagda does not read again by itself, because only
the host knows what it had loaded from the older head. When a read at the current head says it, read the space converged
(`HeadRead::converged`) first. Without `read_again`, an unfinished read is as it was: a node missing under the
head that stands is a loss, and a head newer than this node's has yet to arrive.

A reader that cannot start over takes a hold first (@ref registers_holds). An object got by its id names no head, so a
`Context::control()` read that finds nothing cannot say which it is: read again the value that named it.

@snippet registers.cpp moves

## Following changes

Once loaded at one head, a host follows the space from there. `Context::heads().watch()` on
the space's id posts a notice (`heads::HeadMoved`, a `before` and an `after`) to the
executor given, never inline, each time this node's committed head moves, by a commit here or
one taken from a peer. The notices form one chain, each one's `before` the `after` of the one
before it, and from 0.9.0 they are delivered one at a time in that order, whichever threads moved
the head and on any executor. Before 0.9.0 two moves made close together on two threads could be
delivered the other way round; a host built against an older Dagda that follows by the names, a
notice whose `before` is not the head it stands at waiting for the one it follows, keeps working.

Read at the head the notice names, its `after`, with `get_at`, `get_register_at`, `list_at` or
`changed`. Do not read the current view for it, with `get`, `list` or a `local` read of the head: a notice can
arrive before the current view has moved, and such a read then answers the older head.

@snippet registers.cpp watch

`unwatch` fences delivery: once it returns nothing more is delivered for the token, and a
notice already posted and not yet run is dropped. It waits for that watch's notice running on
another thread, never for one it is called from, so a notice may unwatch itself. Never call
`unwatch` while holding a lock the watch's notice takes.

`changed(space, before, after, prefix, from, operations)` answers the keys under `prefix`
whose registers differ between two heads this node holds, with both sides as held (a
tombstone is a register here; a side with nothing is none). It reads only where the two
trees differ, so it costs the change, not the map. Applying it from the loaded head to a
notice's `after` brings the host exactly up to that head, and the next notice goes on from
there. Both heads must still be held. When either is not, the answer is unfinished: load the whole
again at the `after` of the newest notice, as for a load cut short.

@snippet registers.cpp changed

## The other node

A commit is accepted on the node that made it and offered to the peers, each of which admits
its stamps and takes it. The other node then reads the same register with the same version:

@snippet registers.cpp peer

A node takes only the forms its build knows. A head written by a later build, in a rule this
build does not know, is not stored and is not taken as corrupt: the node counts it in the space's
`unknown_form_refused` status figure and warns on the first and then every hundredth. Nothing is
remembered against it, so the peer keeps offering the head and the node takes it once its build
knows the form. Upgrade every member before a space is given a rule older builds cannot read.

### Before a node goes for good

A commit returns once the node that made it holds the new head and the tree under it. The peers
fetch the tree's new nodes from it afterwards, and a peer can know the head before it holds them,
so a `converged` read that shows the commit does not mean its tree is there too. Only a space opened
with `RegisterOptions::majority` waits for that (below, from 0.9.0), and `Durability` is for objects
only. In any other space, if the node
goes for good first, the commit is lost with it, and the nodes left refuse what needs the missing
part of the tree, commits included, with "tree node unavailable". A node that stops and comes back
loses nothing.

So before a node is drained, forgotten or wiped, with it still running:

1. Stop its writers.
2. On a node that stays, for each register space: make a `converged` read, and check that
   `SpaceView::short_why` is empty and that the last keys written on the leaving node read there at
   the versions its commits returned in `written`.
3. On the same node, page `Registers::list` over the whole space (an empty prefix) to its end. The
   walk fetches every tree node not held there and keeps it; a page that does not finish means one
   could not be had, so do it again before going on.

Do this on as many of the nodes that stay as should hold the space.

### A commit that outlives its node

Since 0.9.0, `RegisterOptions::majority = true` makes a commit finish only once a majority of the
cluster's agreed members hold it, with the tree nodes it added. Use it for a record that must
survive the loss of the node that wrote it. It costs a round trip to the peers for each commit.
The option is not recorded in the head: it binds only the commits of the node that opens with it,
so every node that writes the space sets it alike.

The majority is of the members, not of the nodes present just then. A member that is down or cut
off still counts. In a cluster of three, two nodes that reach each other finish their commits, and
one cut off from both does not. A cluster of one member is its own majority, and two members need
both. So no answer claims more nodes than hold the commit.

**Known limit: each node counts the members for itself.** Two majorities are sure to share a node only while the counts
are the same or differ by one member at most. A node that lost its state and has heard nobody counts itself alone, and
finishes a commit alone. leases.md lists how else the counts come to differ, and what to do until the mend, which is
open ("The majority is of the members, not of the nodes that can be heard").

Every commit's evidence counts the nodes, whether it finished or not: `mutation.held` is how many
were seen to hold it, this node included, `mutation.needed` how many had to, and
`mutation.members` how many members the cluster has, those away included. `held` is not a count of
all that hold it: the call answers as soon as enough do. In a space opened without the option a
commit answers `held` 1 and `needed` 1: it is on this node alone when the call returns, and the
peers get it afterwards.

When too few members take the commit, `finished` is false and `mutation.short_of_majority` is
true. The write is not undone and is never dropped. It stands on this node, is owed to the peers,
and is in `mutation.outcome`, with each key's version in `written`. A node cut off from both
others in a cluster of three answers `held` 1 of `needed` 2. `mutation.not_offered` and
`mutation.unconfirmed` name the other members, and are filled only for such a commit:

- `not_offered`: not active in this node's roster, so nothing was sent. That is how this node sees
  the cluster, and no proof that the member is down.
- `unconfirmed`: offered the commit, and did not confirm in time that it holds it. It may hold it
  all the same, since its answer can have been lost.

Read both as "not seen to hold it", never as "away" or "does not hold it". A finished commit names
nobody: it answers at the first majority and does not wait for the rest. Write again to confirm it: the next
commit here that finishes carries the earlier one with it. A conditional write must expect the
version in `written`, not the one before.

**A member that has gone for good keeps its place in the count.** While half or more of the
members are away no commit in such a space finishes: each stands on its node, short of its
majority. An operator takes a lost member out with `dannan::Nodes::retire()`, on each node that is
left, and the rest are a majority again. Retire only a node that will not come back: retiring one
that is merely cut off lets both sides of the split finish commits. Leases count the same way
(see leases.md), and so does the caught-up answer of such a space (@ref caught_up "Caught up"). Change
the members one at a time, one retired or one joined, and let every node left be caught up before the
next: two changes before a write has spread can leave a majority that never held it, and nothing
refuses the second today. Until it is retired, drained or stood down included, it also holds back the dropping of tombstones in every
`keep_both` space with a window (see "Tombstones and expiry").

Every member of the roster counts, whether or not it runs Dagda. Which nodes run Dagda is something
each node advertises, not something the members agree, so it cannot be what a majority is counted
of. A cluster in which the nodes running Dagda are not a majority of the members finishes no commit
in such a space and grants no lease. Run Dagda on every member of the cluster it shares, or give it
a cluster of its own.

When the deadline passes first, neither flag is set and the commit may or may not have landed, as
in any space: read the key before writing again.

This is not a lock or a vote. Two nodes can still both write the same key, and a condition is still checked against this node's view alone.

### How a commit settled

Since 0.9.0 every commit's evidence says how it settled in one field, `mutation.settled`, the same
for `Registers::commit`, `Heads::mutate` and `Heads::mutate_delta`. Read it rather than the flags,
which agree with it:

| `settled` | What happened | What to do |
|---|---|---|
| `finished` | The commit stands here (and on a majority of the members, when the space asks for one), or a commit already there covers it. `held`, `needed` and `members` say how many nodes. | Nothing. |
| `short_of_majority` | It stands here; too few members were seen to take it. `outcome`, `written`, `held`, `needed` and `members` say what and how many, `not_offered` and `unconfirmed` which members were not. | Write again to confirm it, expecting the version in `written`. |
| `refused` | Nothing was written: a condition failed (`conflict`), the space or the register space is not open here, the node is stopping or runs with heads off, or the read the commit would stand on was cut short. `why` says which. | Act on `why`; writing again is safe. |
| `stopped` | A long walk inside it was told to stop. | Try again once the node is running. |
| `may_land` | The deadline passed with it still running, or it failed after this node took it. | Read the key before writing again. |

`may_land` is the default, so a case nobody foresaw reads as the safe one.

Until a space is founded a `current` read finds no view, and any other read asks the members first.
Neither the collector's inventory nor a caught-up answer changes that. Beside a founded space, one nobody
could found, or that waits for its founder, holds back neither the sweep nor repair of the node. `dagda.heads.unfounded` in Status names every such space
with its reason, as `<space>:<reason>`, comma-separated; the reason is what follows the last colon:

- `waiting`: the node that founds it, the lowest active id, has not yet run, or the peers have not settled.
  A new cluster passes through this, for the lease space too, so alarm on it only past a bound of your own.
- `refused`: this node tried to found it and could not, for a member not heard from say. Alarm on it at once.
  It stands until a later try succeeds or another node's founding is heard of.

The reason is this node's own: while the founder says `refused`, the others say `waiting`. An unfounded space still holds the sweep on a node configured as a joiner, on a node with no space
founded, where its replica lost its heads and has not recovered them, and where a founding has been heard of
whose head is not here yet.

The first commit into a space a node holds only at genesis reads its peers first, and may found the
space. That read is bounded by the commit's deadline, less a tenth of it (500 ms at most) kept back
for the answer. When a founding's survey of the peers is cut short by it, nothing is founded and the
commit is refused with `why` starting "not founded: the survey was cut short by the read's time
point: ", then each peer that had not answered; give a first commit
a deadline of more than the founding survey (`founding_survey_call`, 2500 ms by default) and the
reserve, or write again. The founding commit is stored on this node and on the peers that answered
the survey; a peer silent to it is not waited for a second time: every founder builds the same
founding commit, so two sides of a split that each found a space converge when they meet.

### How soon the nodes converge

A commit offered as it is made reaches the peers that answer then. A peer that missed it, one
cut off by a split or one that heals into the space with commits of its own, is brought level
by the node's maintenance, never by a host's poll, on a thread of its own, so nothing else maintenance
does holds it back. The bound, with the default options:

- A peer's advert of a newer generation, or a roster event (a node joining, leaving or coming
  back), leaves demand on the space. The next convergence round (`MaintenanceOptions::interval`,
  1 s) runs it: the heads are surveyed, the two branches merged by the space's merge, and the
  merged head committed and offered. A healed pair is level within a round of the heal.
- A peer that does not answer is waited for once a round, whatever the number of spaces: one survey
  (`ExchangeOptions::survey_call`, 2.5 s) and, if it stops answering after that, one offer
  (`ExchangeOptions::write_stall`, 2.5 s). It is then passed over until the next round, and the peers
  that do answer converge without it.
- Known limit: a commit's head is offered to every peer present at once, so a silent one keeps it from no
  other. The next head waits for that silent peer's offer to run out, `survey_call` at most, and at most
  once in each `dead_after`.
- A member that has not opened the space is no holder of it. It answers so when it is offered the head, and the
  run is complete without it. Once it opens the space there is demand again, and it is offered the head.
- A run that fails (a peer not answering, a merge that cannot yet be made) is retried once the
  events after it settle (`ExchangeOptions::convergence_settle`, 1 s after the last), and at
  most `ExchangeOptions::convergence_max_delay` (10 s) after the first of them. A run that fails
  within the settle of the events that started it is retried once they settle, even if nothing
  arrives after it: a heal is such a burst, and both sides' first runs may fail on it.
- With no new event, a run that failed after its burst had settled waits
  `ExchangeOptions::retry_backoff` (30 s), doubling to `ExchangeOptions::retry_backoff_most`
  (300 s).

### A converged read has one time point

A host's converged read asks its peers within one time point, `ExchangeOptions::survey_call`
(2.5 s) after it begins: the survey, each head's holders and each fetch of a head's history all
end by it, and no stage starts past it. A node runs every space's host jobs on one worker, so
this bounds how long one read can hold the others behind it.

A read the time point cuts short still answers, with the best head it had by then (this node's
own at least), and says what it left in `SpaceView::short_why`, each `<host> (<stage>)`. Nothing
is written on such a view: a mutation that would stand on it refuses with `HeadsNotReady`,
naming why, and a lease claim reads by majority instead. Readers of the space queued behind a
short read take its answer rather than asking the same silent peer again, until newer news is
heard. `Space::converged_short()` counts the reads cut short since start, and
`Space::converged_short_last()` gives the last one's why.

A read does not wait for a member that is away, and no read is refused because a node is down.
`SpaceView::unheard` names the agreed members and active peers that have not said what they hold,
those away among them: any of them may hold a write this view lacks. **A read is whole only when
`short_why` and `unheard` are both empty.** The two differ in what they stop. A read with a
`short_why` is not written on, starts no merge and founds nothing. A member in `unheard` stops
none of that: the space is merged, founded and written as ever, and that member's own head is
merged when it is heard. Until it returns or is retired it is named in every converged read.

Every view says where its answer came from in `SpaceView::from` (contract version 10), so a host
never matches the words of `short_why` to tell a local answer from a converged one:

| `from` | The answer |
|---|---|
| `held` | A head held here, as it stands: a local read, or a view a commit here installed that no converged read has stood on since. |
| `converged` | A converged read's, and the reads of the current view after it. |
| `named` | The head the caller named (`get_at`, `list_at`, `lookup` and `list` with `at`). |
| `own_head_after_failure` | A converged read could not merge the heads, and this node's own head stands in; `short_why` says why. |

A merge that cannot be made now sets the other head aside and serves this node's own head, labelled
so in both fields for every read that view serves, the current view's included. Unlike a read cut
short, that view is written on as ever, and its merge is maintenance's. The label goes with its
cause, and only with it: a commit made here while a head stands aside is read as this node's own head
too, not as `converged`. Once no head stands aside (a change of membership, or the set-aside expiring), the next
converged read merges again and answers `converged`. `RegisterRead::from`, `RegisterList::from`,
`HeadLookup::from` and `HeadListing::from` carry the source of the view they read.

A view is reused for a moment (`ExchangeOptions::view_ttl`, 250 ms, unless a peer says something
new, and longer while this node itself writes). It keeps what its read heard, and members away by
now are named as well. The first commit into a space stands on a read of the peers' heads and may
found the space: `CommitOutcome::unheard`, in `mutation.outcome`, names the members that read had
not heard. A later commit asks nobody and names nobody. `HeadRead::local` and `HeadRead::current`
ask nobody, so an empty `unheard` there says nothing (a local read on a node with no head yet
converges, and names them). A read by majority (`Space::converged_by_majority`) names nobody here:
short of its majority it says who does not count in `ComparedView::left_out`.

`HeadRead::local` never goes back: a commit it has shown is in every later local read of this
process, and under every commit made here after it. When another node's head passes the one a commit
stands on while its edit runs, the edit is run again on that head; a commit passed again and again
is refused with `HeadsNotReady`, and nothing of it stands. `mutations_remade` in Status counts them.
The promise ends at a restart, and does not cover a head set aside, a recovery, or a head that can
no longer be rebuilt here. A converged read makes no such promise.

A read takes another node's head for this node's own only once every node of that head's tree is
here, since the head's author may be the only one that has them. Those not had by the time point
make the read short; what was fetched stays, and the next read, or maintenance, goes on from there.
So a node that was away while much changed may refuse writes with `HeadsNotReady` for a few reads
after it returns: retry them. A node with no head yet takes one at once and fetches its tree as it
is read.

The merged head moves each node's committed head, so a host's watch posts it and `changed()`
from the head the host loaded at shows the winner. Maintenance must run for any of this: a test
fixture with it off (`SimStoreOptions::maintenance`, off by default) sees only its own writes
and those offered to it as they were made.

## What Context::registers() offers

`Context::Registers` is the contract's part for register spaces (contract version 3):

| Call | What it does |
|---|---|
| `defaults()` | The options a hosted system opens with: HLC stamps, a 30-day tombstone window, every node. |
| `open(name, options)` | Opens or joins the space; a head recording other options is refused, saying so. The node's HLC clock is filled in for an HLC space. |
| `commit(space, ops)` | The ops in one commit, all or nothing, with each key's new version or the conflict. |
| `reform(space)` | Makes a `later_write_wins` space keep both, by name; refused with `form_not_read` while a member has not said it reads the form. |
| `get`, `get_register`, `list` | Reads at the current view, each naming the head it read. |
| `get_at`, `get_register_at`, `list_at` | The same reads at a named head this node holds. |
| `changed(space, before, after, ...)` | The keys whose registers differ between two held heads, both sides. |
| `now()` | The expiry clock, wall nanoseconds. |

`get`, `get_register` and `list` ask no peer. On a node that is cut off, or only behind, a key written
elsewhere is finished with no value, and one removed elsewhere is still found. The answer's `from`
says which view it read (`held`, `converged`, or `own_head_after_failure`), not whether that view
is behind. A host that refuses on finding nothing (a token check, say) then reads the space with
`HeadRead::converged` and, if `short_why` and `unheard` are both empty, the key again with `get_at` at
that view's head. A member that is down stays in `unheard` until it returns or is retired.

In a space every writer opens with `RegisterOptions::majority`, a majority is enough: ask
`Heads::caught_up` with `Freshness::fresh`, and if `caught_up` is true read the key with `get_at` at
the answer's `at`. No value there means no commit that had finished before the call holds the key. A
member that is down does not matter while the rest are more than half (@ref caught_up "Caught up").
Commits made before the space was opened so are not covered until they have spread: once, on one
node, wait for a fresh answer with every other member in `peers_compared` and `behind` empty, then
finish a commit there.

Watches are `heads().watch` on the space's id, as for any head space. Every call takes a
deadline, and has an asynchronous form whose completion is posted to the executor the caller
passes, and a synchronous form that waits for it. A space not opened through `registers()`
on this node is named as such in `why`.

The whole example, as it is built and run:

@include registers.cpp
