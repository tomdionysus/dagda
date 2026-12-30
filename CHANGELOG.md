# Changelog

## 0.9.0 (not released)

**The move to 0.9.0 is one way and stops the whole cluster.** The domain key wrap is wrap/2 only (below), with no
wrap/1 path; Dannan's custody is v2 after `dannan-custody upgrade`; and Dannan 0.16.0 speaks wire version 4 alone, so
a 0.9.0 node and an earlier one refuse each other at the handshake, each saying why where it can. Every node moves
together and none goes back but from its copy (`docs/guide/upgrade.md`). A node's state is marked layout v20
at its first open (below); its objects stay v19. The SHA-384 cut, which earlier entries and the names ending in `_v20`
call layout v20, takes the number after it: what is here for it is computed beside v19 and written nowhere yet.

On Dannan 0.16.0. The program's root changes, because `dagda::Node` takes the wrap suite and the storage key (below).

Changed:

- **Collection no longer stops while commits never do.** The pass that built an inventory of what is referenced used to
  remove nothing, and under commits that never pause every pass builds one, so nothing was ever removed. It now removes
  what the complete inventory before it also found unreferenced: past its grace, unclaimed, and with no newer head known
  since the build. A tombstone goes in such a pass only if both inventories hold the same one past its grace, or both
  call it stale. An object either inventory names is kept and its grace starts again. A host's own pass over
  `ledger::Collector`'s steps gets this through `InventoryStep::previous`.
- **NOTICE: a yes means the object was made young.** Putting bytes a node already held, using again a tree node a commit
  finds in the store, and claiming an object said yes on finding it there, however old it was, so the collector could
  take it before the head that names it stood. Each now renews the object's time before it answers: a put, a
  sealed copy put again, a claim here or on a member, and a member that takes a head renews all that the head's changed
  keys hold of what it has. A key written again with the same object renews it too. What cannot be renewed is a failed
  put, or is answered as not held; a disk that refuses goes offline as for a failed write, and a head whose own tree
  nodes cannot be renewed is not taken. The new time of a packed object is on the disk before the
  answer; that of an object in a file of its own may be lost with the power. Nothing changes on the wire.
  `docs/guide/objects.md`.
- **The claims ledger keeps claims that name their space** (`contract::ClaimStore::retain_named`, `release_named`,
  `named_claims`). Each is one author's, for one space, a commit's or a put's; a release for one space ends that space's
  claims alone, and nothing bounds how many spaces or authors claim one object. They are two more tries beside the
  ledger's own (`retention/ledger-data-named`, `retention/ledger-control-named`) and two more journal operations. The
  marker `retention/ledger` now says "2": an older ledger is brought up at its first open, its claims read as claims with
  no space, and an older Dagda does not read the result. A ledger with a trie missing is refused, never read as empty.
  `dagda-migrate` moves, writes down and compares them with the rest. `--reverse` refuses by name, before its first
  write, a state that holds such a claim, the time an object was put again, or put numbers: layout v18 has no place
  for them.
- **What is put under a writer's hold is claimed for it, everywhere it is counted.** `Objects::write`, `Control::put` and
  `Control::offer` have forms that take the hold of `Heads::hold`. The object is the hold's before the call returns, and
  every holder counted in the evidence has claimed it, for the hold's space and number, before it stored the bytes. A
  holder that has seen the number closed says so by name (`put_closed`): put again under a new hold. Where no number can
  be given nothing is sent, and the evidence says why (`ControlOffer::why` for an offer). Taking the hold and its number
  waits on the state device on the caller's thread, inside the deadline. A write that names both a hold and
  `WriteOptions::claim` throws. One hold now serves several threads (`heads::OperationHold::add`). The forms without a
  hold are as they were.
- **A put's claim is as durable as its ticket, and is made again wherever the put is.** A ticket is given only once the
  claim is on the state device, and a barrier whose claims cannot be made durable acknowledges nothing. A barrier's probe
  carries the claim, so a holder that restarted makes it again before it says it has the object. A copy owed to a member
  that did not answer is owed under the claim, over a restart of the writer too, and goes out as a plain copy once the
  number is closed.
- **The state says v20 from its first open, and an older Dagda refuses it.** `<state>/storage-layout` moves from
  `dagda-state-layout-v19 <domain>` to `dagda-state-layout-v20 <domain>` before the node writes anything else, because a
  released Dagda does not know a claim that names its space and could free what it holds. Objects, packs and backend markers
  stay v19 and none is rewritten. There is no way back to an older Dagda on that state but the copy taken before
  (`docs/guide/upgrade.md`). `dagda-migrate` ends at v20, and goes back to v18 from either.
- **A holder learns which puts are closed.** A head carries it. For a hold dropped with no commit, the author's answer
  to `dagda/heads/get_authors` does: it now carries the closed put numbers and the heads they were read beside, and
  counts only where every one of those heads is known. Nothing is released by it yet.
- **The count of disks online is the count now.** A disk that failed stayed in `StoragePool::online_backends()` until the
  pool's next look at its disks, so the readiness report and what a node tells its peers of its store said it was still
  there. The count now moves with the disk.
- **A read at a head let go says so: "gone, read again".** `HeadLookup`, `HeadListing`, `HeadChanges`, `RegisterRead`,
  `RegisterList` and `RegisterChanges` have a `read_again`, set when the read could not finish because its head was
  replaced here and what it named may be collected. A host that reads at a named head takes the head as it is now and
  reads from the start. `heads::TreeNodeUnavailable`, a `DecodeError`, is what a tree's walk throws for a node that is
  not there. `docs/guide/registers.md`, "Reading at a named head".
- **Message types and the memory owner are names.** Dannan 0.16.0 gives a message type its number from its name, so
  Dagda's numbered ranges are gone. The store's types are `dagda/<message>` (`dagda/put_object`, `dagda/get_object`
  and the rest of `dagda/store/messages.h`), the wrap keys' `dagda/get_wrap_key` and `dagda/wrap_key_reply`, heads'
  `dagda/heads/<message>`, and the payload's memory owner `dagda/object_payload`, which appears by that name in
  Dannan's `RetainedMemoryStats::owner_names`. Logs and evidence give a type by its name. Nothing changes for a host
  that only calls the contract.
- **A host that runs heads under its own types names them.** `heads::Numbers` (a first number and offsets) is
  `heads::Types`, one name per message, and `ExchangeOptions::numbers` is `ExchangeOptions::types`
  (`NodeOptions::exchange.types`). Each field is a `heads::Named`: the name, with the number Dannan gives it, usable
  wherever a `net::MessageType` is wanted. A host that set `numbers.first` sets each name instead, as
  `"my-system/heads/<message>"`; two owners' names cannot collide where their numbers could.
- **The device slots wait on Dannan's `sched::ClassWaits`,** served by class and then by arrival, so a newcomer no
  longer takes a slot that a waiter of its class or higher is owed. The DATA credit arbiter is unchanged.
- **One space nobody can found no longer stops the node's work for the others.** A space whose founding was refused,
  for a member not heard from say, held back garbage collection for every space of the node, and stopped repair and
  the local stages in each pass that tried it; on a node waiting for another to found it, it held back what the
  other spaces had to release. Beside a founded space it now holds back nothing, and the new
  `dagda.heads.unfounded` in Status names it with its reason, `<space>:waiting` or `<space>:refused`.
  A founding heard of whose head is not here yet still holds the marking of garbage, and a node with no space
  founded waits as before.
- **NOTICE: maintenance no longer stops while users are present.** Collection, retention compaction, history truncation,
  pack compaction, rebalance and the scrub were held for as long as user access or bulk writes went on, so a node that
  was never quiet never did them. They now take turns, with repair, on a reserved share of the node: a tenth, rising to
  a half while copies are missing or space runs short, and everything on an idle node. Bulk writes have a share of their
  own, a tenth rising to a quarter. The same shares hold in the DATA credit, where a waiting user request used to close
  the lower classes for as long as one waited. `NodeOptions::share` sets them. An owner that sets repair's weights must
  change: `RepairOptions::foreground_weight` and `repair_weight` are gone, `RepairOptions::share` is in their place, and
  a node gives repair its own. `MaintenanceOptions::idle_bandwidth_fraction` is now 1.0 by default (it was 0.10), and
  neither bandwidth fraction can take rebalance and the scrub below the share. New status lines:
  `dagda.maintenance.share_per_mille` and `.beside_users_us`. `docs/guide/background-work.md`.
- **The survey and the inventory's build are paid from background work's share.** Each walks everything referenced, and
  neither was held beside a user; a survey for what the node had itself gained was not paced at all, so a node taking
  writes could walk it all again in every pass. An owner that runs the steps itself gets both inside
  `Repair::survey` and `Collector::inventory_step`, which may now answer `held_back` for the share too, with
  `retry_at` for when to ask again (a held survey is in `AvailabilityService::due()`), and a gate says
  "inventory behind, its rebuild held back".
- **A repair pass that ends whole rests.** While a claim walk or a retry kept repair turning, the whole list was
  walked again in every step: about thirty passes a minute over the same 27,220 objects on one node, moving nothing.
  A pass is now made again when a list, the members or the disks change, when an object nobody could supply can be had,
  or after ten minutes; retries are met when due as before. New status lines say what repair is doing:
  `dagda.repair.owing`, `.pulls_listed`, `.pulls_due`, `.claim_walk.data_per_mille` and `.claim_walk.control_per_mille`.
  `docs/guide/background-work.md`.
- **NOTICE: caught up counts what a majority write counts, and names the members that stopped.** In a space with
  `majority`, a node is caught up when it and the members it covers are more than half of Dannan's agreed members, the
  set a write there needs a majority of. Members that had stopped in an orderly way, and those answering that the
  space is not open there, were left out of the count, so the last node up could report itself caught up without a
  write the others had acknowledged (Louhi's finding). A peer active and outside the agreed roster now counts for
  nothing. **With two members, a clean stop of one leaves the other neither caught up nor able to finish a write until
  it returns or is retired.** In a space without a majority the answer is decided as before, but `CaughtUp::unheard`
  now names a member that stopped in an orderly way: a host that waits for it to be empty waits through a planned
  stop too. `docs/guide/caught-up.md` has the rules, and why members are changed one at a time.
- **NOTICE: a converged read names the members it did not hear.** `heads::SpaceView::unheard` lists every agreed member
  and active peer that has not said what it holds, those away among them. A read was called whole when only the peers
  asked had answered, so a member that was down, or silent for the whole call, went unsaid. A host that must know it
  has seen every write now checks that `short_why` and `unheard` are both empty. Nothing is refused, delayed or merged
  differently because of it. `CommitOutcome::unheard` says the same of the read a space's first commit stands on, which
  may found the space without a member that wrote it alone. Both are new last members of structs in the local API;
  nothing on the wire or on disk changes. `docs/guide/registers.md`, "A converged read has one time point".
- **NOTICE: a commit short of its majority names the members not seen to hold it.** `MutationEvidence` gains two lists of
  node ids, filled only with `short_of_majority`: `not_offered`, the members not active in this node's roster, to which
  nothing was sent, and `unconfirmed`, those offered the commit that did not confirm in time. Neither says that a member
  is away or does not hold the commit; a lost answer leaves a holder in `unconfirmed`. A finished commit names nobody,
  since it answers at the first majority. In the C++ API `heads::SpaceServices::confirm` answers a
  `heads::MajorityOffer`, which `heads::CommitNotReplicated` is now made from. Nothing on the wire or on disk changes.
  `docs/guide/registers.md`, "A commit that outlives its node".
- **NOTICE: a member that was away gets the claims made meanwhile.** A register commit's claims on the other members were
  owed in memory: a restart lost them, so did a bound on their number, and a member that did not answer in time could
  stay without them. Its copies of those objects were then never collected there. Now the commit marks each other member
  behind, durably, before it is answered, and a member whose claims did not all land has this node's claims ledger
  walked for it when it is back, over restarts of either. A member away stops no commit. One refusal is new: past 262144
  claims kept on objects this node does not hold, a commit is refused with a reason that says the record is full. Each
  commit that marks a member writes one more small record to the state device. At its first open on 0.9.0 a store walks
  every member once. A copy placed on another member is claimed there too once it lands (`StoreOptions::placed_claims`
  bounds those waiting). New status lines: `dagda.store.claims_behind`, `.claims_no_store`, `.claims_unknown`,
  `.claims_elsewhere` and `.claims_elsewhere_bound`; `dagda.heads.<space>.claims_left_to_walk` replaces
  `.claims_owed_dropped`. `docs/guide/registers.md`, "What a member that was away is owed".
- **NOTICE: a fetched copy is stored with its claims.** A copy that a node fetched to keep had no claim there, so that
  node never freed it. The node now asks the member that served it for its claims, with the new message
  `object_claims` (775, answered by 776), and records them before it stores the copy. A copy whose claims cannot be
  had is not stored, and repair tries again. Repair stores a cached copy in the background, no longer in its step.
  `contract::ClaimStore` gains `retain_dots`, many claims under one sync.
  `docs/guide/registers.md`, "What a member that was away is owed".
- **NOTICE: a commit over a CONTROL object nobody present has is refused.** Only DATA was. A CONTROL object that could not
  be had from any node present was dropped from the claim, and the commit was published naming it. Now a commit that
  brings one in is refused, as for DATA, and both refusals say which objects are missing. What the parent already named is
  not looked for, as before. A host with its own map must list new CONTROL objects in `heads::Introduced::brought` beside
  the DATA ones, and `heads::ClaimBarrier::retain_control_here` answers `ControlClaimed`. `docs/guide/objects.md`.
- **NOTICE: a fetched CONTROL copy takes its sender's claims.** A tree node that a read fetched from another member had
  no claim here, so this node never freed it. The reply that carries a CONTROL object now carries the sender's claims
  on it as well, and they are recorded before the bytes are stored. A copy whose claims cannot be recorded is not
  stored. The reply's old form is refused by name, never misread. Claims that name their space are not carried yet.
- **A space nobody has founded is never read from the collector's own look at it.** The collector's inventory, and a
  caught-up answer, left a view of the genesis record in a space not founded yet. For 250 ms after, `local` and
  `converged` reads were answered from it as finished, with no member asked. Now they leave none, and a read asks the
  members as it always should have. A `current` read of such a space finds nothing, where it could find an empty view.
  The space still holds no sweep back, unless this node's replica of it lost its heads and has not recovered them, or
  the node is configured as a joiner (`ExchangeOptions::joiner`), where it holds the sweep until founded, as before.
- **A keep-both space sweeps a tombstone only when every member that may hold the space is known to have it.** A
  member whose state has a head space it has not opened yet now answers `space_held_not_open` in place of
  `space_not_open`, and holds the sweep, named in `sweep_held_by`, until it opens the space or is retired. Before, a
  sweep made while such a member started could drop a reform's answered marks, and its old head could then bring back a
  register removed since. A member on a Dagda older than the keep-both form holds the sweep whatever it answers. A
  member that runs no Dagda, or runs it with `NodeOptions::heads` off and no head space in its state (a second flag in
  the `dagda/forms` advert says so), no longer holds it. Such a starting member is also in `CaughtUp::unheard` until it
  opens the space. Retire a member before taking Dagda off it (`docs/guide/registers.md`).
- **The domain key wrap is post-quantum (wrap/2).** A domain key is wrapped to a member by the hybrid KEM
  X25519MLKEM768, the shared secret through HKDF-SHA384 into an AES-256-GCM key, the record signed by the wrapper's
  identity key. The wrap key pair is the KEM's, derived from a node-local seed. Every algorithm is a port of
  Dannan's (`dannan/crypto/ports.h`), and the program's root picks them: **`dagda::Node` takes a
  `domain::WrapSuite`** (KEM, KDF, AEAD, entropy, identity verifier and hash, by reference) as its second
  constructor argument. The `dagda.wrap` advert names the key by KEM id, hash id and SHA-384 digest, and every node
  advertises, certificate or not. wrap/1 records and adverts are refused; there is no compatibility path (the
  maintainer's 2026-11-04 ruling).
- **The storage key is the root's, by constructor (cluster key v2).** Dannan's cluster key is now version 2
  (SHA-384, HKDF-SHA384); domain v1's storage key is made by the program's root from the same file loaded as version
  1 (`dannan::identity::cluster_key_v1`), so data sealed under it still opens. **`dagda::Node` takes the
  `std::shared_ptr<const domain::StorageKey>` as its third constructor argument**, and refuses a null one;
  `NodeOptions::key` and `StorageKey::derive_v1` are gone. `migrate_state`, `migrate_state_back`,
  `migrate_heads_alone` and `write_manifest` take the storage key, not a `ClusterKey`.
- **On the crypto ports and custody v2 of Dannan 0.15.0.** The root builds Dannan's `StandardSuite` and gives
  it to `dannan::Node` and custody. The node-local key stays on the bridge until the SHA-384 cut: HKDF-SHA256 from the
  seal root (`Identity::derive_local_v1`), which the ledgers and node-local heads on disk are sealed under, and the
  node's startup WARN names it and says the move comes with a later layout, whose migration re-seals
  them under Dannan's HKDF-SHA384 `derive_local`. The wrap key moves to `derive_local` now (nothing persisted is wrapped to it).
  **`migrate_state`, `migrate_state_back` and `write_manifest` take the node-local key from the root**, not
  custody; `StorageKey::derive_node_local(custody, kdf_v1)` makes it, through the suite's `kdf_v1`. An operator
  runs `dannan-custody upgrade` before `dagda-migrate` on a node whose custody is still v1
  (`DomainStorageKey.TheNodeLocalKeyOutlivesTheCustodyUpgradeOnTheBridge`).
- **Every clock, file system and store device is the root's (Dannan 0.15's ports).** The program's
  root makes the clocks, the file system and the store files. `contract_ioc_check_test.cpp` fails when the library
  reads a clock's `now()` or `time()`, names Dannan's real clocks or environment, or names the POSIX adapters
  (`PosixFileSystem`, `PosixLocalStoreFiles`) outside their own files. It does not yet catch a direct POSIX file call;
  widening it is 0.9.0's IoC work. The root makes them once and hands them on, and they outlive what they are handed to. **`NodeOptions::wall`, `files` and `store_files` are required** (null until set, and a node
  given none refuses to open, naming it); so are `LocalStore::Services::store_files`, `ReplicaOptions::files`, `MigrationOptions::files` and
  `ManifestOptions::files`.
  `heads::RegisterMap` takes the wall clock and the steady time source it stamps by. `store::posix_local_store_files()`
  is gone: the root holds a `store::PosixLocalStoreFiles`. A maintenance stage, a barrier and a disk's service are
  timed on the clock their owner runs on, so under a stepped clock they take the time the test gives them.
  `MigrationOptions::time` and `ManifestOptions::time` are what the progress lines' rate is measured on
  (`dagda-migrate` gives the steady clock); with none, the lines say what was read and no rate. A node's steady time is its Dannan context's, so a test that
  steps a node's clock steps its network too (its dials' retries included).
- **A release's packages ask for the same Dannan on every architecture, and the package build checks it.** 0.8.6's
  library asked for Dannan 0.14.2 or newer on arm64 and 0.14.1 on amd64, each from the Dannan on its build machine,
  and the development package for 0.14.0, so a host pinned to 0.14.1 installed on one architecture and not the
  other. `tools/build-deb.sh` now reads both floors from the packages it has built and refuses a release build
  where either is not the version in `tools/dannan-gated`; a build between tags only warns.
- **The ABI is kept across a minor's patches, and only the public interface is exported.** The library is built
  with `-fvisibility=hidden -fvisibility-inlines-hidden`; the classes and free functions of the installed headers
  carry `DAGDA_EXPORT` (`dagda/export.h`), which the installed fixtures use too. The SONAME is major.minor
  (`libdagda.so.0.9`), the library's package `libdagda0.9`, and the CMake package accepts any patch of the minor at
  or above the one asked for (`SameMinorVersion`); a host's package depends on at least the patch it was built
  with. `tools/ci.sh exports` fails on any exported symbol outside `tools/exports.txt`, and `tools/ci.sh abi`
  compares a patch with the minor's last tag by abidiff (`tools/abi-suppressions.ini`), failing on any change that
  needs a new minor.

Added:

- **A view says where its answer came from** (`heads::ViewFrom`, `SpaceView::from`, contract version 10). It is
  `held`, `converged`, `named` or `own_head_after_failure`, and register reads, register lists, `Heads::lookup` and
  `Heads::list` carry it as `from`. `short_why` stays, for people. A converged read whose merge cannot be made
  now (the owner's merge gives no state, a head cannot be materialised or has no tree, a node keeps going away, or a
  tree node no node can supply) sets the other head aside and serves this node's own. Before, it cached that head with
  no label, so the read, and every read of the current view after it, looked like a merged answer until the set-aside
  ended. Now each says `own_head_after_failure` and why, and the label goes once no head stands aside.
  `docs/guide/registers.md`.
- **An operator can ask which heads name an object nobody holds** (`Node::check_heads`, `dagda/heads/head_check.h`).
  Releases 0.5.0 to 0.8.6 could accept such a commit. The check reads every standing head of every open space, and an
  owner's state, asks every member, and reports each object as held by nobody or not known, with its space, its head and
  the members waited for. It changes nothing on any node. A new question between nodes, `dagda/check_objects`.
  `docs/guide/upgrade.md`.
- **A space of the host's own can feed the collector.** A space whose codec answers `values_say_references` says that
  its values name every object they use, DATA and CONTROL. The claims its commits made on objects no value names any
  more are then released, as a register space's are, and no owner need be registered. A value that cannot say all it
  references is refused at the commit; where a merge brings one, nothing that space claimed is released until the
  value is written again, and Status names it in `dagda.gc.values_unsaid` as `<space>:<key>`
  (docs/guide/registers.md). What a head names beside its tree, the owner's codec lists in full in
  `HeadFields::named_data` and `named_control`; what it leaves out is collected.
- **A node says which authors it made for a space.** A declared space's commits name no writer, so a node asks its
  peers which of the space's authors are their own (two new messages, `dagda/heads/get_authors` and
  `dagda/heads/authors_reply`), and keeps the answers over a restart. What a peer released is collected here once it
  has answered; a peer that left for good before it was asked, or that lost its author record, leaves its garbage.
- **A running reader or writer can hold what it uses.** `Context::Heads::hold(space, view)` keeps on this node all that
  the head `view` is of names, and every id added to it (`heads::OperationHold`), until its last share goes; it is
  refused, "read again", once that head stands here no longer. Given to `mutate` or `mutate_delta` as the new last
  argument, it is kept until the commit has landed or can no longer land, its caller's deadline passed or not. In this
  node's memory only: a restart ends every hold. What is put under a hold has one number
  (`OperationHold::number`), and each head says which of its author's numbers are closed: move the only share into the
  commit to have that commit close it.
- **A CONTROL object put again is on record with the time.** `Context::Control::put` of an object this node's claims
  know, held or released, writes the time into its claims record, durable before it returns; an object never claimed
  gets no record. An earlier build refuses a claims log or record that holds one, so a node does not go back.
- **A CONTROL object nothing in the cluster keeps goes sooner than the grace.** One claimed here and wholly released goes
  after the collector's retry window once every member and every node present has said that no claim, hold, recent put or
  inventory of its own keeps it. One that does not answer, cannot tell, or runs an earlier build leaves the object its
  whole grace, as before. New messages `dagda/unkept_objects` and its reply; see `docs/guide/registers.md`.
- **With no owner, CONTROL released here is swept.** It was never swept without one. An object no claim was released
  for stays, as with DATA.
- **A lease answer says how it settled, and names what it proposed** (contract version 9). `lease::Acquisition`
  and `lease::Release` carry `settled`, a `lease::Settled`: `finished`; `may_land`, when the answer came first
  and the claim may yet land; `short_of_majority`, when it was offered and no majority was seen to hold it;
  `refused`, when nothing was written (too few members compared, or the node stopping or stopped); and `invalid`.
  Both carry `proposed`, the lease the call asked to write, so a host asks `standing()` with it after a
  `may_land` or `short_of_majority` rather than parsing `why`. `lease::settled_name` names each value. Guide:
  Leases, "How an answer settled".

- **`Context::Registers::reform()`**, which makes a space founded as `later_write_wins` keep both, by name: one commit
  that rewrites the head and no register. A write on the old form across it is kept at the heal as an `adopted`
  sibling. Every Dagda node advertises that it reads the keep-both form (`heads::forms_advert`, "dagda/forms"); founding
  a keep-both space and the reform wait until every roster member has said so, and while one has not, the open's
  answer (`SpaceOpened::form_not_read`) and the commit's (`RegisterEvidence::form_not_read`, from
  `heads::FormNotRead`) name the members and nothing is written. A member running no Dagda does not block
  (docs/guide/registers.md).
- **A read of a keep-both space nobody has written finishes empty**, though its founding waits on a member:
  `Context::Heads::read` answers `finished` with no view once every agreed member and every active peer has answered
  that it holds no head of the space. Until then it is unfinished and `why` names those that have not: one away or
  silent, one that has the space in its state and has not opened it, or an older Dagda that has not opened it. The
  read founds nothing. `heads::NotFounded`, a `HeadsNotReady` and now the base of `heads::FormNotRead`, carries them
  in `unproven()` (docs/guide/registers.md).
- **`MutationEvidence::settled`**, how a commit settled in one value: `finished`, `short_of_majority`,
  `refused` (nothing was written), `stopped` or `may_land` (the default: the deadline passed, or it failed after
  this node took it). Set by `Registers::commit`, `Heads::mutate` and `Heads::mutate_delta`; the flags agree with
  it. The table is in docs/guide/registers.md. `heads::CommitMayLand`, a `HeadsNotReady`, is what `heads::Space`
  throws for a commit that failed after its replica took an attempt; every other throw means nothing was written.
- **A space opened past Dannan's cap on a node's adverts says so.** Each space takes two adverts (its generation
  and its write copies) of a node's 64, so about 29 spaces fit. Past that a space still opens and commits, by
  notice, but the refusal was written only at debug. Now `SpaceOpened::adverts_refused` and `adverts_why` say it at
  the open; `ExchangeStatus::adverts_refused`, `advert_refused_why` and `advert_warnings` count it (published as
  `dagda.heads.<space>.*`, with `dagda.heads.spaces_advert_refused` for the node); and the space warns once, then
  at most once per `ExchangeOptions::advert_warn_interval` (a minute). docs/guide/registers.md states the limit.
- **`agree::DurableStore`**, a durable `dannan::agree::AcceptorStore`: one agreement space's promises and values on
  disk, so a node that restarts still holds every vote it answered for: each file has a salt of its own and is sealed
  under a key drawn from it and the node-local key, by the `dannan::crypto::Suite` given in `Parts`. It takes the
  place of Dannan's `MemoryStore`, whose votes end with the process. A store that cannot show it is whole does not vote
  until `caught_up()`.
  **A node moving from `MemoryStore` opens it with `fresh` false**: it has voted, and has no files to say so.
  `DurableStore::Figures::seals` counts its frames sealed. The node's status counts the seals made under each root key
  since it opened, `dagda.keys.domain.seals` and `dagda.keys.node_local.seals`, from `StorageKey::seals()`.
  `DurableStoreOptions::max_value_bytes` is 16 MiB by default; `max_queued_bytes` (twice that by default) bounds the keeps
  waiting for the disk, and one past it is refused and asked again. No frame is longer than `chunk_bytes` and 1 MiB. `docs/guide/agreement.md` is the guide, and
  `examples/agreement.cpp` a node that stops and comes back. A node restored from a backup removes its stores'
  directories first (`docs/guide/restore.md`), so that it denies no vote.
  Its files are format 2: every slot record also holds Dannan 0.16.0's stamp floor and forget floor, written as zero
  here, and a file holding either refuses the open, naming the file and the floor, since this version would drop it.
  A later Dagda that keeps the floors does so in these bytes, with no migration.
  `founding()`, `bind()` and `open_for()` let an act that founds a space show that no store in it ever voted: a store
  that has kept nothing can be bound to the act, does not vote while it is bound, and votes once the act opens it.
- **`agree::SpaceFounding`**, that act, on every node as `Node::space_founding()`. A space whose stores are all empty,
  such as one whose nodes moved from `MemoryStore`, takes no change until an operator runs `found()` once on one node.
  It asks every member of the agreed roster, opens nothing until every store is bound, names each member that holds it,
  and may be run again. **Every node must run this version first**: one without the call holds the act. The status shows
  each space served, `dagda.agree.<space>.state` and `.why`. New message types `dagda/founding`
  and `dagda/founding_reply`; `NodeOptions::founding`.
- `dagda-agree-bench`, built and not installed: keeps a second on a given disk, beside what the disk itself allows.
- **`Context::Objects::unreferenced` lists what a node holds that nothing names** (contract version 9): DATA objects
  its inventory does not refer to, no claim holds and nobody has touched for the orphan grace, or for the age the
  caller gives, never less than the collector's retry window. A page at a time, in id order, each with its size and
  age. It deletes nothing: a host that wants the space before the grace has run passes what it chooses to
  `Objects::remove`. It is refused, with the reason, while the inventory is missing, incomplete or behind.
- A guide to upgrading a cluster (`docs/guide/upgrade.md`): a node at a time within 0.7.0 to 0.8.6, what to wait for
  between nodes, what does not go back, and the claims a node before 0.8.0 never recorded; the move to 0.9.0 stops
  every node.
- **`DistributedStoreOptions::founder`**: the host's word that a node is configured with no peers to join. While such a
  node has never met another, a read of what it does not hold ends `not_found`, where it ended `unavailable` for ever
  (Ath's finding on 0.8.2). Off by default, and every other node's reads are unchanged.
- **Repair brings the CONTROL objects a node's heads name and it lacks.** A node that was away while commits were made
  got their tree nodes only when something read them. Repair now asks the members for them with no read, a bounded part
  at a time and on its own credit. What no member present can send is asked for again after a second, then less and
  less often up to every five minutes, and at once when the membership changes. `dagda.store.control_missing` counts
  what is lacking, and `dagda.store.control_missing_basis` says whether that count rests on every head.
  In a tree space that does not declare its values (`SpaceSpec::values_say_references`) it brings the tree nodes and
  what the codec reports, and the basis stays `incomplete`: what a value names unreported is not found.
  `docs/guide/background-work.md`.
- **Repair copies the DATA that nothing names.** With no `ReachabilityProvider` registered, repair pushed only what a
  register or declared space named, or nothing at all: a disk lost for good left every other object one copy short until
  the host wrote it again. A node now sends what it holds to those that should hold it and lack it, except what was
  claimed here and released. With a provider nothing changes: what it names, and no more.
  `docs/guide/background-work.md`.
- **`dagda.heads.<space>.head_offers_deferred`** counts the times a member present did not take a new head. The log line
  that said so at debug is now a warning.
- A node publishes `dagda.store.owed`, the objects whose copies it still owes nodes that were away, and
  `dagda.store.owed_control`, the same for CONTROL offers and claims. Both at 0 means it has no such debt on
  record. The counts were kept before and not published.

Fixed:

- **A catch-up that did not hear the peer it is behind is retried.** A peer's notice that this node is behind starts
  a catch-up read. When a member that is not away refused or failed every request for the whole read, the read left
  it out, settled on this node's own head and gave no reason, and the catch-up counted itself done: the node stayed
  behind until another notice or a maintenance round. Now such a read, one that moved nothing, counts as a failed
  catch-up and is retried with the usual backoff, as is one that failed or was cut short while a head stands aside.
  Members marked away are not waited for.
- **A large claim batch holds at most 33 locks, not 65.** The claim guard has 32 stripes in place of 64, so
  ThreadSanitizer's deadlock detector, which tracks 64 locks a thread, no longer gives up on a host that claims a few
  hundred objects at once. In memory only: no format or message changes. Unrelated ids share a stripe more often.
- **The caught-up tracker takes its locks in one order.** Its notice of the space moving took the tracker's hold inside
  the watch's gate, and an answer that left the tracker idle closed that gate under the hold. Both run on the tracker's
  one strand, so they could not deadlock, but ThreadSanitizer reports the inversion in a host's own run (found by a
  consumer on 0.8.6). The notice now posts what needs the hold. Nothing a caller sees changes
  (`HeadsCaughtUp.ATrackerLeftIdleByAnAnswerAfterItsSpaceNoticeKeepsOneLockOrder`).
- **A history cut no longer drops a commit that is stored but not yet accepted.** A majority offer stores a commit on
  a peer and then accepts it there, in two calls. When a peer's history reached 256 records between those calls, its
  cut re-rooted at the committed head and took the stored commit with it. The accept was then refused without a
  word, and a healthy commit came back short. The cut now carries every stored entry that is not in the committed
  head's ancestry: an offer still in flight, or a second writer's sibling. Each goes after the root as a whole entry.
  It stays until it has been stored, by the node's own steady clock, for longer than the writer's whole offer,
  doubled (2 x (3 x `call_deadline` + `majority_offer_call`)). Then the next cut lets it go and logs that at info. A
  refused accept now logs its reason at info, the first and every hundredth. A cut that would leave the history no
  shorter is not made (`HeadsReplica.ACutKeepsACommitStoredAndNotYetAccepted` and three more).
- **The collector learns a quiet peer's author, and keeps what it learnt over a restart.** This mends 0.8.5's rule,
  that nothing is released under an author not known to be a space's own. What a node had learnt of its peers' authors
  was held in memory only, and was learnt only from a commit read as the head with the head before it held here. So
  after a restart, where a peer had been quiet since, or where the head before had been missed, that peer's released
  claims stayed, and the objects they hold with them, **with no limit on the time**. Nothing was released wrongly. Now
  what is learnt is kept in each register space's directory (`author-proofs.meta`, under the node-local key; a file that
  is damaged, or in a directory put back from a copy, counts as empty); a head before that is not held is asked of the
  peers by its hash, at every pass until one gives it; where the head is a merge, the commits it joined are read so,
  32 commits at a look: one past them proves nothing, and Status names the space in `dagda.gc.merges_past_bound`;
  and in a `keep_both` space any register the peer has standing tells its author. No format or message changes. What is still open: an author not learnt whose node stays quiet, where no register or head tells it,
  keeps its claims until it commits again (docs/guide/registers.md).
- **A lease with an empty name, a scope holding a NUL, or a key past `max_lease_name` is `invalid` at once.** An
  empty name was written as a lease keyed by its scope alone, and an over-long one failed only after the
  majority read had been spent; now acquire, take-over and release answer `invalid` and ask nothing of any node.
- **Head notices arrive in the order of the moves.** Two moves of a space's head told on two threads close together
  (a commit here and a peer's taken by the exchange) could reach the watcher's executor the other way round, and
  were then delivered out of order, though `heads::Space::watch` promised the order of the moves. Each watch now keeps
  its moves in order and each post delivers the oldest not yet delivered, so notices arrive one at a time and chained,
  on any executor. A host that follows by the names, as `docs/guide/registers.md` advised, needs no change.
- **The caught-up tracker takes its locks in one order.** Its space watch's notice took the tracker's hold inside the
  watch's gate, and an answer that left the tracker idle closed that gate under the hold. Both run on the tracker's one
  strand, so they could not deadlock, but ThreadSanitizer reports the inversion in a host's own run (found by a consumer
  on 0.8.6). The notice now posts what needs the hold. Nothing a caller sees changes
  (`HeadsCaughtUp.ATrackerLeftIdleByAnAnswerAfterItsSpaceNoticeKeepsOneLockOrder`).
- **The SimNodes fixture fails what used to hang** (`docs/guide/simulation.md`). A simulated call to a node that is down,
  or that stops before it answers, fails within a second or so of the world's time, as a refused or reset connection
  does; it was held to the call's own deadline. And a world stepped on another thread than the one that made the
  `SimStore` throws `std::logic_error` naming the mistake; it stood still until `run_paced`'s bound with no cause given
  (found by a consumer; `SimStore.AWorldSteppedOffItsOwnThreadSaysSo`). A `SimStore` closed or destroyed on another
  thread throws too, which from its destructor ends the process: make, step and destroy it on one thread.
- **A fresh caught-up call is not held by an ask begun before it.** With the table kept (a watch, or keep-both's
  sweep), an ask of a peer sent into a cut was still in flight when the cut healed, and a fresh call made then waited
  for it to time out (`caught_up_call`, 2.5 s) and then for the retry backoff, so it named the healed peer unheard.
  The tracker now replaces such an ask, at most once per `caught_up_min_interval`, and a failed ask that a later call
  is owed is asked again at once (`SimStore.AnAskStillInFlightIntoAHealedCutDoesNotHoldAFreshCall`).
- **`heads::RegisterStampAhead` is exported**, so a host can build it and catch it by type across the library's
  boundary (`HeadsRegisterMap.AHostBuildsAndCatchesAStampAheadRefusal`).
- **A first commit into a new space no longer outlives its deadline across a split.** A node holding a space only
  at genesis reads its peers before its first commit, and founds the space when none holds it: a survey of
  `founding_survey_call` and then the founding commit stored on every active peer, each waiting out a peer cut off
  by the split, about 5 s together. The read is now bounded by the commit's deadline less a reserve (a tenth, 500 ms
  at most), a founding it cuts short founds nothing and is refused with its reason, and the founding commit is
  stored on this node and the peers that answered the survey, not waited for again on one that was silent (every
  founder builds the same one).

- **One silent peer no longer keeps a new head from the others.** After a commit, a node made the commit's claims on
  each peer and only then offered the head, to one peer after another. A peer that was present and answered nothing
  held every other peer back for as long as those calls could wait (Ilmarinen's finding). The claims and the head now
  go on a thread each, and the head is offered to every peer present side by side. Known limit: the next head can still
  wait for a silent peer's offer to run out, `survey_call` at most, and at most once in each `dead_after`. Nothing on the wire or on disk changes.
- **A member that has not opened a head space no longer holds its convergence back.** A node offers each space's head
  to every active member, and counted one that answered `space_not_open` as one still to be reached. So where members
  open different spaces, the holders' demand stood for ever: the run was retried without end, released objects were
  never marked for the collector, and repair went on with an old inventory. Such a member is now no holder of the
  space, is not sent its history, and is offered the head once it opens the space. One that refuses for another
  reason, or does not answer, is retried as before.
- **A claim's record no longer grows with the space's authors.** Releasing an object's claims copied the head's whole
  clock into its record. Past 682 authors the record did not fit, and since the release was journalled first, the node
  refused to open its store afterwards. A record now names only the origins whose claims were released, and no change is
  journalled that cannot be applied. A store stopped by such a frame opens with this version.
- **A CONTROL claim says what it left out.** `Context::Claims::retain` skipped an object this node lacked and could not
  fetch, and answered `held_here` true with nothing named, even when it had claimed nothing. `ClaimEvidence::unheld` now
  names those objects for CONTROL as for DATA, and `held_here` is false when none was claimed. Commits are unchanged.
- **A delete works whatever the length of the clock.** Other nodes refused a delete whose clock named more than 4,096
  authors. They now read any clock a head can carry (65,536).
- **What is owed to a member away past Dannan's horizon stays owed.** The pass that pays owed copies worked out who
  was owed from the nodes it knew, and Dannan forgets a node away for `forget_after` (30 days). A debt to such a
  member was found paid and forgotten, DATA and CONTROL, and the member was never given the copies when it returned.
  Every member of Dannan's agreed roster now keeps a debt open, known or not, one stood down or drained included,
  and what is written, offered or claimed while a member is forgotten is owed to it too. `Control::offer` and
  `Control::copies` name such a member in `absent`, and `copies` counts it in `wanted`.
- **What is owed to a member whose store has not opened yet stays owed.** A node is known to its peers before its store
  has opened, and is in no replication set until then. A debt ended when the members in the set were paid, so a node
  last heard of while it was opening never had its copy, and a write made meanwhile owed it nothing. A node now says from
  its first record that it will hold DATA (the advert `dagda/hosts`), and one that has said so counts as a member still
  to be paid until it has opened; the advert goes once `dagda/extents` stands in its place, so an open store's
  record carries no more adverts than before. A member that runs no store is owed nothing, as before. 0.8.x has this fault,
  0.8.6 included. Upgrade: a node on 0.8.x
  sends no such advert, so while one is still opening it is missed as before. The move to 0.9.0 stops the whole
  cluster and is one way, so no 0.8.x node is present once it is done.
- **The caught-up tracker takes its locks in one order.** Its notice of the space moving took the tracker's hold inside
  the watch's gate, and an answer that left the tracker idle closed that gate under the hold. Both run on the tracker's
  one strand, so they could not deadlock, but ThreadSanitizer reports the inversion in a host's own run (found by a
  consumer on 0.8.6). The notice now posts what needs the hold. Nothing a caller sees changes.
- **A retired member is owed nothing and is in no replication set.** `Nodes::retire` takes a node out of the agreed
  roster, but it stayed among the nodes known until the horizon: what was owed to it was never settled, and every
  write, copy count and delete went on naming it as a member without a copy. Its place in the set now goes to the
  next node at once.
- **A node with no owner registered and no register space open frees what its claims have released.** It freed nothing,
  ever: its collector skipped every pass and an instant delete kept every copy, so deleted objects stayed for good on a
  node that only stores, and on any node whose hosts had not reopened their spaces. Its claims now decide alone. An
  object claimed there and wholly released goes at an instant delete, or by the sweep once the grace has run; one still
  claimed, or never claimed there, stays. `gc.passes` counts these passes (`gc.skipped` did) and `gc.state` says the
  sweep goes by the claims alone. What remains: a node away while an object is named again holds only the released
  claim, so it frees its copy, and repair restores it from the nodes that hold the new claim.
- **A deferred `replicated` write that ends short of a majority is no longer met.** When no further copy could be had
  promptly, the write lowered what it sought to the copies that landed, so `WriteEvidence::met` held with one copy of a
  set of three, through `Context::Objects::write` as well as the store's own. `met` now always means what the level
  promises, a majority of the replication set for `replicated`, and `sought` stays the level's floor. The old answer,
  every landed copy durable with the rest owed to prompt replication and repair, is the new
  `WriteEvidence::landed_durable`, as Macha's batch needs it. A host that answers its own clients on `met` (a mail
  server's 250, say) gets the majority it asked for. In every earlier release, read `acknowledged()` against the set
  instead. Found by reading the code for a hosted system's question.
- **The instant delete's documentation names the inventory it reads.** `Objects::remove` keeps an object the node's
  last published inventory refers to. A node publishes it at the start of each collector pass, not at a commit, so an
  object a commit has just stopped naming answers `kept_referenced` until the next pass. The headers said "current
  inventory", which read as the head as it stands. No behaviour changed.
- **A CONTROL debt is no longer forgotten because a peer was silent.** A node that had lost its own copy of an object
  it owed asked its peers for one, and forgot the debt when none came, even when the peer holding the last copy was
  only cut off or away. It now forgets the debt only when every other node known has answered that it does not hold
  the object; a copy a peer holds and cannot read is answered as `storage_unavailable`, not `not_found`. The peers are
  asked at once, not in turn, after the debts that can be paid, and a pass spends about `owed_retry` on it. What the
  collector removes is no longer owed. `ControlLocal::lacking` names the peers that said they do not hold the object.
- **A stop ends a bounded CONTROL fetch at once.** `ControlObjectFetch::fetch_within` waited out its bound when a peer
  did not answer, and held the node's stop for it.
  In 0.8.6 the same fetch, then `pull_within`, brings only the tree nodes of a head space that a node lacks, so there a
  peer that does not answer can hold a stop for up to `ExchangeOptions::tree_node_call`, 2.5 s by default. That is read
  from 0.8.6's code, not measured.
- **A read no longer joins a fetch its last reader has left.** A fetch abandoned at its reader's deadline stayed
  joinable until its cancelled calls were told, so a read of the same object in that time asked no holder and failed
  with the old fetch, though a holder could answer. The fetch now ends as its last reader leaves
  (`SimStore.ADataFetchUnderAOneWayCutEndsByItsDeadlineNamingThePeersGivenUpOn`).
- **A CONTROL offer ends by its caller's deadline (contract version 9).** `Context::Control::offer` took no deadline and
  asked each peer in turn, a presence probe (`control_call`) and then the graph (`metadata_call`), so under a one-way cut a
  caller was held both bounds per unreachable peer, one peer after another: about 340 s each at the defaults (Ilmarinen's
  finding). `offer(ids, deadline)` and its asynchronous form `offer(ids, deadline, executor, done)` ask every node present
  at once and end by the deadline; `ControlOffer::given_up` names the present nodes that had not taken every object by
  then and `absent` the nodes known but not present, all of them owed as before. `offer(ids)` stays, now bounded by
  `control_call` and `metadata_call` together for all peers at once, and is **deprecated**: new code takes the
  deadline form, and existing callers move to it
  (`SimStore.AControlOfferUnderAOneWayCutAnswersByItsDeadlineNamingThePeersGivenUpOn`). It is removed at the next
  contract version change.
- **A CONTROL claim's deadline bounds its work, not only its answer (contract version 9).** `Context::Claims::retain`
  answered the caller at its deadline while the store went on claiming, each peer in turn within its own call bounds, on
  one of the store's workers. The deadline now reaches the store: the peers the claim needs are asked side by side, every
  call within what is left, none once it has passed, and the worker is freed. `ClaimEvidence::given_up` names the present
  nodes asked that had not taken the claim by then, and `owed` says the rest is owed under the same dot. In
  `DistributedStore`, `retain_control(ids, dot, scope, writer, deadline)` returns a `ControlClaim` and `retain` takes the
  deadline; the forms without one are bounded by `claim_bound()` and **deprecated**
  (`SimStore.AControlClaimUnderAOneWayCutEndsItsWorkByItsDeadlineNamingThePeersGivenUpOn`).
- **A DATA claim's deadline bounds its work too (contract version 9).** The holders were asked in rounds, each round
  given the whole presence bound, so a one-way cut held a store worker past the caller's deadline, and a holder that
  would have answered was not claimed on. Every call is now placed within what is left, a silent node leaves time for
  the others and is asked nothing more, and `ClaimEvidence::given_up` names it. In `DistributedStore`,
  `retain_data(ids, dot, scope, deadline)` returns a `DataClaim`; the form without one is bounded by `claim_bound()`
  and **deprecated** (`SimStore.ADataClaimUnderAOneWayCutEndsItsWorkByItsDeadlineAndClaimsWhereItCan`).
- **A silent holder no longer uses up a read's deadline (contract version 9).** A read asked one holder at a time, and one
  that kept its session and never answered held it until the deadline passed, the holders that would have answered never
  asked. With a deadline, a holder that has sent nothing for half of the time left when it was asked has the next asked
  beside it, and the first good copy is taken (`SimStore.AReadUnderAOneWayCutIsServedByTheHolderThatAnswers`).
  `ReadResult::given_up` names the peers that had not answered a read that brings nothing
- **Making a DATA object local ends by the caller's deadline (contract version 9).** `Context::Objects::ensure_local(id,
  options, deadline)` and its asynchronous form bound admission, the cache, the fetch and the write here as one time, and
  `store::DataLocal` says whether it is held, why not, and which peers had not answered
  (`SimStore.ADataFetchUnderAOneWayCutEndsByItsDeadlineNamingThePeersGivenUpOn`). `ensure_local(id, foreground)` is
  **deprecated**. `hydrate` keeps to `options.deadline` in its cache write too
- **Making a CONTROL object local ends by the caller's deadline (contract version 9).** `Context::Control::ensure_local`
  took no deadline and asked each peer in turn, each call given the whole per-peer bound, so a one-way cut held the
  caller, and a store worker, that bound once per peer. `ensure_local(id, deadline)` and its asynchronous form ask every
  peer present at once, keep the first copy that checks, and end by the deadline; `store::ControlLocal` names the peers
  asked and, when it is not held, those given up on. `ensure_local(id)` stays, now bounded by `fetch_bound()` (one
  `metadata_call`) for every peer at once, and is **deprecated**
  (`SimStore.AControlFetchUnderAOneWayCutEndsByItsDeadlineNamingThePeersGivenUpOn`).
- **A wait's barrier and the probe after it share one deadline.** When a peer had restarted since a deferred write, the
  probe that asks it again was given the whole of the wait's deadline a second time. The wait answered in time, but the
  copy stayed marked as being asked, so the next wait asked nothing about it until the probe ended. The probe now has
  what the barrier left, and an asynchronous wait's time counts from the call, not from when a worker took it up.
- **Putting an object on this node ends by the caller's deadline (contract version 9).** `Context::Objects::put_here(id,
  data, frame, deadline)` and `put_deferred_here(id, data, frame, deadline)` hold one time across this node's admission
  and, on a node that hosts no extents or cannot take it, the put elsewhere. The forms without a deadline are
  deprecated and end where they did.
- **The store's calls over every node end by a deadline (contract version 9).** `DistributedStore::replicate_all` and
  `erase_all` have forms with a deadline that ask every node at once and answer with a `SpreadEvidence`: the nodes that
  did as asked, those that refused and why, and those given up on. `has_on` with a deadline says when a peer did not
  answer, which the old form reported as not holding the object, and `valid_on` with a deadline leaves out the ids not
  answered for in time. The old forms are deprecated and end where they did.
- **A node whose state was put back from an older copy loses no commits.** It gave its new commits numbers it had
  already used, and its peers could then let them go as already seen. A node now tells from its own files that they were
  copied back, or from a peer's head that its numbers were used, and goes on under a new author. The step by hand in
  `docs/guide/restore.md` is needed only where the files cannot show it; the guide says where. **A host that keeps the
  dot of a commit must take it from the attempt that succeeded:** an attempt that finds the restore is made again under
  the new author, so `MutationContext::dot` can differ between two attempts of one mutation.
- **A peer that lets a commit go on its clock alone no longer counts among its holders.** The commit then has no
  majority and is answered so.
- **Also in 0.8.6:** the lease's majority read, the converged read bounded by one time point and the commit refused on a
  head stamped past `max_ahead` (the next three entries) shipped first in 0.8.6, whose notes below describe them; the
  entries here add what 0.9.0 has beyond that.
- **A lease stands, and is released, only as the lease the claim answered.** `Leases::standing` held on the holding
  node for any lease of the record's epoch or an earlier one, whatever else it said: a default `Lease` stood there and
  `release` with it let the real lease go, and a lease that had ended (released, or taken over by another node) stood
  again once its node took the name back at a later epoch, and released the new one. `standing` now holds only when the
  lease given names this node and equals the record (holder, epoch and claim time), and `release` lets go only a lease
  that stands. A host that keeps the lease `acquire` or `take_over` answered with and passes that is unaffected; one
  that builds a `Lease` itself, or passes an older one after a later claim, is answered `holds` false
  (`LeaseKeeperTest.ALeaseTheHolderWasNeverGivenNeitherStandsNorReleasesThere`,
  `LeaseKeeperTest.AnEndedLeaseDoesNotStandAgainWhenItsNodeTakesTheNameBack`; `docs/guide/leases.md`).
- **A lease's majority is of the cluster's agreed members, not of the nodes active just then.** After about 30 s of a
  split each side counted itself as the whole cluster, and both could be granted one lease at one epoch. Now a member
  that is down or cut off still counts, so a split alone no longer does that. **Known limit: each node keeps its own
  count of the members.** While the counts are the same, or differ by one member at most, at most one side is granted
  the lease. Where they differ by two or more (a node that lost its state, one away for two or more changes, a join lost
  in a crash, a member not retired on every node), both sides can still be granted it. The mend is open, and majority
  commits have the same limit (`docs/guide/leases.md`). **The cost: no lease is taken, released or taken over
  while half or more of the members are away, so in a cluster of two nodes neither takes over from the other while it
  is down.** `Nodes::retire()` takes a node gone for good out of the count. Every majority counts so, a host's own
  majority spaces included (the entry on `heads::RegisterOptions::majority` below; `docs/guide/leases.md`).
- **A lease is claimed only on a record compared with a majority.** `acquire` and `take_over` can
  now answer `failed`, with nothing written, where they claimed before. `docs/guide/leases.md` says when and what to do.
- **A converged read holds its space for one `survey_call` at most.** A peer that never answers could hold a converged
  read, and every call queued behind it on the space, for several survey calls. One time point now bounds the whole
  read; a read cut short answers this node's own head and says so (`SpaceView::short_why`), and readers queued behind
  it take its answer instead of surveying again. Status keys `dagda.heads.<space>.converged_short` and
  `.converged_short_last` (`docs/guide/registers.md`).
- **A node takes a head for its own only once it holds the head's tree** (a fault since the first release). A commit's
  new tree nodes are on its author alone until a peer asks for them. A head a peer offered was checked, for the nodes of
  its own commit; one learned by a read or by maintenance was not. Where the head came as a whole record (a merge's
  does) and its author was then lost for good, the node was left on a tree it could not read, and the space refused
  writes. Both paths now fetch every node the head has beyond this node's own head. A read that cannot have them by its
  time point answers this node's own head and says so (`SpaceView::short_why`); what it fetched stays, and the next one
  goes on from there. A node with no head yet takes one as before, since it has nothing to keep.
- **A converged read no longer misses a notice heard while the read before it was out.** The view counted as read all
  that had been heard by the time it was stored, so a head announced during a read, or before a commit or a `local()`,
  stayed unread until `view_ttl` ended or the background merge brought it. Now only a read that began after a notice
  answers it; the read after a commit asks the peers when one has spoken since the last read. Tests:
  `HeadsSpace.ANoticeHeardWhileAReadIsOutIsReadByTheNext`, `HeadsSpace.ANoticeStandsUnreadThroughACommitAndALocalRead`.
- **A commit no peer would take is refused.** In an HLC register space whose head carries a stamp more than
  `max_ahead` past this node's wall time (written while a clock was set ahead), every commit throws the new
  `RegisterStampAhead`, naming the space and how far ahead, and nothing is written. Until now such a commit was
  acknowledged by its writer and refused by every peer. One error line when it begins (at open too), one info line when
  it ends; Status gains `dagda.heads.<space>.stamp_ahead_ms` and `stamp_ahead_refusals`. `RegisterOptions` gains
  `logger`, filled by `registers().open`; `SpaceSpec` gains `status`, and `on_head` is now also told of the head a space
  opens on. A `RegisterMap` serves one space: `spec()` under a second name throws `std::invalid_argument`.
- **A `Context` call after or during `Node::stop()` is refused, not a crash.** The `Context` is made with the node and
  lives as long as it; until the open and from the start of `stop()` every call that reaches the store answers through
  its own outcome ("the node is stopping", posted to the caller's executor for the asynchronous forms; empty, false or
  zero where the outcome has no reason), and a watch token from before the stop withdraws nothing. A call already inside
  the store when `stop()` begins finishes first; no call ever waits to enter, so calls may nest. A DATA admission from
  `Context::devices().admit_data` may be held past the stop and dropped after it; it must go before the node is
  destroyed. This mends the 0.8.6 known issue.

New:

- `Context::Heads::restored`, `watch_restored`, `unwatch_restored` and `clear_restored`, `Context::state_restored` and
  `clear_state_restored`: whether this node was restored, in four answers that stay apart (`docs/guide/restore.md`).
  Status keys `dagda.restored.marks`, `dagda.heads.<space>.restored_marks` and `.restore_peers_compared`.
- **Documentation: "The problem is Time"** (`docs/guide/time.md`, linked from the README and the guide's first
  page): why every node's clock must be synchronised, the bounds Dannan holds it to (two seconds against most of the
  roster, five seconds for a peer's stamp), and what to install and how to wait for it on each platform.
- **A register commit that outlives its node** (`heads::RegisterOptions::majority`). A commit in a space opened with it
  finishes only once a majority of the cluster's agreed members hold it. One that fewer took is unfinished, with
  `MutationEvidence::short_of_majority`, and the commit that stands on this node in `outcome` (a register commit's
  versions in `written`); a head space's mutation with `SpaceSpec::majority` says the same, where it gave only a reason
  before. **The majority is of the members, never of the nodes present** (the maintainer, 2026-12-24): a node cut off
  from the rest keeps its write and answers short, 1 held of the 2 a cluster of three needs, where it used to count
  itself the whole cluster after about 30 s and answer finished. **The cost: with half or more of the members away no
  commit in such a space finishes until they are back or an operator retires those gone for good
  (`Nodes::retire()`); two members need both.** Guide: Registers, "A commit that outlives its node". Test:
  `SimStore.AMajorityRegisterCommitOutlivesItsNodeAndOneCutOffSaysItStandsHereAlone`.
- **Every commit says how many nodes hold it.** `MutationEvidence::held`, `needed` and `members` are filled on a
  finished commit as on a short one (they were filled only on a short one): the nodes seen to hold it, how many had
  to, and the cluster's agreed members. A space that asks no majority answers held 1, needed 1: the commit is on its
  node alone when the call returns. `heads::CommitOutcome` and `heads::CommitNotReplicated` carry the same counts.
  Test: `SimStore.ARegisterCommitSaysHowManyNodesHoldItAndOfHowManyMembers`.
- **A peer's wrap key, fetched from the node** (`domain::WrapKeys`, `Node::wrap_keys()`). `fetch(peer, deadline,
  executor, done)` asks the node for the key its advert names, over the session Dannan's handshake authenticated,
  checks it against the advertised digest, and keeps it by digest; it gives the key with the certificate Dannan's
  handshake proved for the node, or why there is none. New message types `dagda.get_wrap_key` (775) and
  `dagda.wrap_key_reply` (776). Tests: `DomainClusterKeys.APeersWrapKeyIsFetchedFromItCheckedAndKeptByDigest`,
  `DomainClusterKeys.AWrapKeyRequestCarryingBytesIsRefused`, `DomainWrapKeys.AWrapKeyReplyIsTheKemIdThenTheKey`; fuzz
  target `domain_wrap_key_reply`.
- **A node's own reads never go back.** `Space::local()` (`HeadRead::local`) could show a commit and then an answer
  without it: when another node's head tied with the one shown and had the lower hash, or when a commit made here took
  the place of its parent while a head past that parent had been read. A tie now stays with the head shown, or one that
  covers it, and a commit whose parent another head passed while it was made is made again on that head, under the same
  dot. That spends no attempt; after `Space::remakes_max` (32) of them, or past the caller's deadline, the commit is
  refused with `HeadsNotReady` naming it, and nothing was committed. **NOTICE:** an edit can run more often than
  `retries` says, so it must be safe to run again, as before. The promise holds for the life of the process, and not
  past a head set aside, a recovery, or a head that can no longer be rebuilt. New Status figure per space:
  `mutations_remade`. Tests: `HeadsCommit.AConcurrentHeadDoesNotTakeBackWhatALocalReadHasShown`,
  `.ACommitDoesNotTakeBackAHeadReadWhileItWasMade`, `.AParentPassedOnceDoesNotSpendTheOnlyAttempt`,
  `.ACommitWhoseParentIsAlwaysPassedIsRefusedAndNamesIt`.
- **The SHA-384 cut's storage key label**, `domain::storage_key_label_v2` ("dagda/storage/2"): the key the cut
  re-seals the store under, `StorageKey(v2.derive(storage_key_label_v2, 32))`, pinned to Dannan's known answer
  (`DomainStorageKey.MatchesDannansVersionTwoKnownAnswer`).
- **A WARN at startup while the store is on the bridge key**: a v19 store's ledgers are sealed under the node-local
  bridge key, and the node says so once per store, saying the move to the v2 keys comes with a later layout.
  It names no tool this release lacks and claims nothing of which master the root's storage key came from,
  so a cluster founded on the v2 storage key is not told it is on the SHA-256 bridge
  (`NodeSeams.AStoreOnTheBridgeKeyWarnsOnceAndNamesTheMigration`).
- **The SHA-384 cut's ids, computed beside v19's**: `store::object_id_v20`, `heads::space_id_v20`, `domain::domain_v2`
  and `domain::node_local_domain_v2`, SHA-384 through the Hash port the root chose, as Dannan's
  `identity::Digest48`; a hash of any other size is refused (`LayoutV20Ids.*`, known answers from the design). The
  prepare phase maps v19 ids to them before the cut.
## 0.8.6: a node cut off is not caught up, a heal fetches what it learns, and a short lease release no longer hides

On Dannan 0.14.x. Contract version 8, unchanged; what it adds is new fields and counters. The library's package is
`libdagda0.8.6`. No hosted system changes anything. 0.8.6 writes nothing on the wire or on disk that 0.8.5 does not,
so nodes can be moved one at a time; see "Mixing 0.8.5 and 0.8.6" below. Take 0.8.6 where a host reads the caught-up
signal, takes leases, or runs with maintenance off.

Fixed:

- **A served read or write of DATA no longer waits without a deadline** (a liveness fault since 0.1.0, fixed in 0.8.6). A
  peer's `get_object`, `get_objects`, `put_object` or `remove_objects` waited for the node's DATA credit with no deadline
  of its own, since the request carries none, and was ended only by the arbiter's no-progress window. Any release
  anywhere restarts that window, and the arbiter serves its waiters in no order, so a request passed over while other
  work came and went could be held for as long as the traffic lasted, its handler and memory with it, long after its
  asker had given up. It now waits at most `StorageServerOptions::data_wait`, 120 s by default: Macha's no-progress
  window, 180 s inside the asker's `call_no_progress` of 300 s, so the refusal reaches the asker first. Past it, the
  request is refused `503 storage_busy` ("DATA resource admission busy past its wait; try later"); repair retries it on
  its backoff (1 s doubling to 10 minutes) and a read asks the next holder. A node stopping still answers
  `503 stopping`. Repair's store of an object a fetch brought has the same bound,
  `DistributedStoreOptions::data_wait`. When Dannan's requests carry their caller's deadline, `data_wait` becomes the
  ceiling over it.
- **DATA credit is handed to each class's waiters in the order they came** (a fairness fault present since 0.1.x). The
  arbiter woke its waiters with no order among them, so a request needing more than was free could be passed over for
  as long as smaller work of its class kept taking each piece as it was freed. Waiters now queue by arrival within
  their class, classes keeping their priority (a waiting foreground request still closes the lower classes): one that
  does not fit holds back later, smaller work of its class, `try_acquire` included, until it fits or its own deadline
  ends its wait, when the next is served at once. `DataResourceStats::head_expiries` counts heads that left the queue
  so. Dannan 0.16.0 orders its `ClassWaits` the same way, and Dagda's own ordered wait goes when it moves to it.
  Known limit: the device slots (`IoReserve`) keep Dannan's unordered waits in 0.8.6. Every take is one slot, so no
  waiter is larger than another; a newcomer can take a slot just freed only before the waiter it woke runs. They
  become ordered when Dagda moves to Dannan 0.16.0.
- **A node cut off from every holder no longer answers caught up.** It counted only the peers it still heard as holders,
  so a node alone after a split compared none and answered caught up with `peers_compared` zero. The holders are now the
  agreed members, less this node and those where the space is not open; one that is not active counts as unheard. A
  majority space is caught up when this node and the holders it covers are more than half of them; any other space when
  every active holder has answered, more than half have, and none is ahead (`docs/guide/caught-up.md`).
- **A node behind after a heal fetches the head it learns a peer has.** The caught-up signal found a peer's head this
  node did not cover and handed it to nothing: with maintenance off nothing fetched it, and the node stayed behind however
  often it asked. Now each uncovered head is told to the exchange once while the committed head stays put. With
  maintenance on, the convergence loop's next run fetches it; with maintenance off, one catch-up read at a time runs,
  bounded by `survey_call` and tried again on a doubling backoff while it fails.
- **A lease release no majority held no longer hides itself.** A claim no majority holds is marked on its node so the node
  does not read it as its own. A release was marked the same way, so it hid too: the node read no record, proposed epoch
  1 beneath the release, and was answered `lost` by every later `acquire` until it restarted. A short release now stands
  on its node as written, and the next `acquire` claims at the epoch after it. The record written is the same as in
  0.8.5 (no holder, the old epoch plus one); only how its own node reads it has changed.
- **A lease claim reads the record from a majority first.** A claim was proposed on this node's own view, which can lag
  the record, and cannot answer for an epoch given out elsewhere once the node has been put back from an older copy. A
  claim now reads the record from a majority of the active nodes, the majority its commit needs, within half the call's
  deadline. Short of that it is `failed`, `why` names each node left out and why, and nothing is written. A node alone is
  its own majority. A release reads no majority: it gives up only this node's claim (`docs/guide/leases.md`).
- **A converged read is bounded by one time point.** Each stage of the read (the survey, a head's holders, each fetch of
  its history) had a deadline of its own, so a silent peer at each could hold the read far past `survey_call`. The read
  now asks nothing past `survey_call` from its start. A read cut short serves the best head it had, names what it left in
  `SpaceView::short_why`, and is counted by `Space::converged_short()` and `converged_short_last()`. Readers queued behind
  it take its answer rather than survey again (`docs/guide/registers.md`).
- **A commit on a head stamped past `max_ahead` is refused.** A space whose head carries a stamp more than the clock's
  `max_ahead` past this node's wall time (written while a clock was set ahead) refuses every commit with
  `RegisterStampAhead`, and writes nothing, since every peer would refuse the head it made. It clears when real time passes
  the stamp. Before, the commit was made and the peers refused it at admission.

- **`unwatch` fences delivery, for the head watch and for caught-up (a fault shipped in 0.8.5).** A notice already posted
  when `unwatch` was called still ran, and caught-up could post a notice after `unwatch` returned, so a host that unwatched
  and then freed what its notice wrote to could write to freed memory. Now nothing is delivered for a token once `unwatch`
  returns: a queued notice is dropped, and `unwatch` waits for the token's notice running on another thread, never for one
  it is called from. Stopping a node, or destroying a space, withdraws every watch the same way. The caught-up tracker no
  longer withdraws its own space watch while holding the lock that watch's notice takes. Never call `unwatch` while
  holding a lock your notice takes (`docs/guide/registers.md`, `docs/guide/caught-up.md`).
- **`remove` keeps objects while the inventory is behind.** A node's half of `Objects::remove` now checks that the
  inventory it reads still describes the state, once before deciding and again before any copy goes. One that is behind
  keeps every copy as `kept_referenced`, and the node's `why` says so. With no owner registered, the register spaces are
  checked directly and nothing waits. With an owner registered, a `remove` that arrives while a maintenance pass is
  running keeps its copies and names the pass; it is not waited on, and the same `remove` goes through once the pass
  ends. The contract is unchanged.

Tests:

- **The repair memory case no longer depends on the machine's speed.** A fetch refused while the holder was busy put its
  pull off for a retry due on the node's real clock, and the case's 50 steps did not wait for it, so the case failed on a
  loaded or slow machine (the arm64 package build, twice). The joiner now runs on a stepped clock, one fetch is refused on
  purpose, and the case steps the clock to each retry the store reports. The case's cluster keeps a peer alive however far
  the clock is stepped (its test default declares a peer dead after 1.5 s), since the case is about memory, not liveness.
  No library code changed.
- **A caught-up case's notices no longer outlive their sink.** Four cases declared the sink their notices are written
  to after the test cluster, so a notice still queued when the case ended wrote into freed memory (a heap corruption on
  the x86-64 CI run). Every sink is now declared before its cluster.
- **The release tree passes its own format and docs checks.** An undocumented counter
  (`Exchange::catch_up_failures`) gained its line, a guide reference to a page this release does not
  carry became plain text, and two files were formatted. No behaviour changed.
- **Four cases no longer depend on the order two threads run in.** A bounded pull's case holds the holder's answer until
  the silent peer has its ask; the two survey-bound cases step their clock to the bound rather than moving it once; and
  a collector case waits for the space's whole tree before it stops the node that wrote it. No library code changed.

The 0.8.6 tag first stood on 942ad182, before the bounded and ordered DATA waits, the unwatch fence, the caught-up sinks, the repair memory case and the
checks above, and was moved here on both servers together before any package was published (the maintainer, 2026-12-14
and 2026-12-15).

Known faults, not fixed here (the rest of 0.8.5's list stands):

- **A register commit can be lost, and its space left refusing commits, when the node that made it goes for good soon
  after** (every release so far; the fix is in 0.9.0). A commit writes the new nodes of the space's tree on its own node
  and returns; the peers fetch them from it afterwards. A peer offered the head refuses it until it holds the nodes the
  commit added, but a peer that learns of the head by a read takes it without them. If the only node holding them never
  comes back, reads that need them and every commit that does are refused there with "tree node unavailable". A
  `converged` read says the peer knows the head, not that it holds the tree. `Durability` does not cover this: it is for
  objects, and a register commit takes none. `heads::RegisterOptions` has no majority option before 0.9.0. A head space
  opened with `SpaceSpec::majority` is acknowledged only once a majority hold the nodes the commit added. A node that
  stops and comes back loses nothing. Before removing a node for good, follow "Before a node goes for good" in
  `docs/guide/registers.md`.
- **A node restored from an older copy of its own state can lose writes it has acknowledged.** 0.8.5 planned the fix
  for 0.8.6; it is in 0.9.0. Until then, follow 0.8.5's step: an empty `author-chain-broken` file in each directory
  under `heads/` before the node first starts (`docs/guide/restore.md`). From 0.8.6 such a node's lease claims are made
  on a view compared with a majority, so it no longer proposes an epoch already given out.
- **A release or a claim of a lease that missed its majority can still end a lease another node holds**, as in 0.8.5: it
  is offered again when the cluster heals, and where another node claimed at the same epoch meanwhile, the earlier time
  wins. Check `standing()` before each action. Only the second half of 0.8.5's entry, the node answered `lost` though the
  lease was free, is fixed.

Mixing 0.8.5 and 0.8.6. Read from the code, not tested: no test runs the two versions side by side. 0.8.6 changes no
message, no field and no record on disk; its majority read and its catch-up use requests 0.8.5 already answers, so a
0.8.5 node counts toward a 0.8.6 node's majority. A release short of its majority is the same record in both, and the
mark that hid it in 0.8.5 is kept in that node's memory only, so a 0.8.5 node reads a 0.8.6 node's release normally and
hides only its own. Mixing adds no way for two nodes to hold one lease at one epoch. Until every node runs 0.8.6, each
0.8.5 node keeps its faults: restart one that is answered `lost` for a free lease, and finish the move promptly. A
0.8.6 node refuses its own commits on a head stamped past `max_ahead`; with clocks within that bound a 0.8.5 node makes
no such head.

Downgrade: 0.8.5 opens the store 0.8.6 used, as it is. Going back brings the faults above back.

Known issue:

- **A `Context` call after or during `Node::stop()` is unsafe.** Stopping a node destroys its `Context` and the parts
  behind it, so a call made through a `Context&` held across the stop, or racing it, can crash (Ilmarinen's stop test:
  a lease released after stop). Stop the host's own callers first, then the node. 0.8.5 has the same fault. Fixed in
  0.9.0, where the `Context` lives as long as the node and a call on a stopped or stopping node is refused with
  "the node is stopping".

## 0.8.5: repair does not stall, and the collector keeps what a new head names

On Dannan 0.14.x. Contract version 8, unchanged. The library's package is `libdagda0.8.5`. No hosted system changes
anything; an owner with a `ReachabilityProvider` of its own reads the note at the end. The first four faults below, a
disk read error taken for a torn tail, and a write the disk refused lose a copy or leave one missing. Take 0.8.5.

0.8.4 was published for amd64 only, and has those faults. Anyone on 0.8.4 for amd64: move to 0.8.5. Stop the node, and wait
if its package is not there yet. On arm64 the version
before this one is 0.8.2, which has them too, as the notes on each say.

Fixed:

- **The collector no longer deletes what a head the node has just accepted names.** 0.8.4 listed this as a known fault.
  It took an object past `NodeOptions::garbage_grace` whose new claim had not arrived, and lost its last copy if no
  other node held one. There were two ways in: a head accepted while a sweep was running, and a head accepted beside
  another of the same generation, which left the collector's list standing as current. The list is now out of date as
  soon as the set of accepted heads changes, and each delete, of DATA and of CONTROL, checks that first. Up to 0.8.4,
  do not set `garbage_grace` shorter than the longest time a node may be away. That advice stays: no node can count a
  head that has not reached it (`docs/guide/objects.md`).
- **Repair sends an object that costs more than its credit can bank.** A push costs the object's size times the owners
  lacking it, and the bank holds the larger of an extent and five seconds of the link, within `max_window_bytes` and the
  transfer pool. A push that cost more never started, and what was queued behind it on that node waited too. With 16 MiB
  extents and two owners lacking a copy, that takes a link under 6.4 MiB/s or a window under 32 MiB. The step that
  stopped there started no pull either, so nodes that all repair could hold one another short: three nodes, each holding
  one object the others lacked, stopped at 6 copies of 9, in two tests on 0.8.4's code. Such a push now starts from a full
  bank and the rest is owed, so repair still keeps to the link's rate.

  **Who it reaches.** Repair sends peers only what its node's inventory names: what a registered
  `ReachabilityProvider` names and, from 0.8.1, the DATA the open register spaces name. A node with neither sends
  nothing by repair and cannot stall there; the first known fault below says what that leaves out.

  What follows is read in the code of 0.5.0, 0.7.0, 0.8.2 and 0.8.4, which are alike here; only the two runs above were
  made. A push of size S to the k owners lacking it is refused while `k x S > max(E, min(W, 5 s x speed))`, with E the
  extent size, W the lesser of `max_window_bytes` and the transfer pool less 4 E, and speed the sender's own estimate of
  the link. One owner lacking a copy is never refused. Two are below 6.4 MiB/s at 16 MiB and 1.6 MiB/s at 4 MiB; three
  below 9.6 and 2.4. Foreground work does not move the bound. **No lost copy is needed:** a write is acknowledged with
  the copies its durability asked for, and when repair surveys before the rest are delivered, it holds that push at the
  head of its queue, and everything behind it, after the copies have landed. So a large write over a slow line can stop
  a node's repair. The node looks again when the set of peers changes, a peer's used space shrinks, it loses an object
  itself, or its inventory is rebuilt. A commit rebuilds the inventory, so it can free such a node, but only where a
  copy has landed since the last look; it is no remedy. Writes, the copies owed for them and reads do not use repair's
  credit and go on. An older node in this state shows, under `dagda.`, `repair.gate.last` as `credit` and
  `repair.gate.credit` rising, while `repair.copies_pushed`, `repair.copies_pulled`
  and `repair.bytes` stand still and `repair.last_credit_bytes` stays at the full bank.
- **Repair no longer rests while a copy waits on a retry.** An object a peer could not settle at once (a copy promised
  and lost, a fetch that failed, a peer already fetching it) is tried again after a second, then at doubling delays. A
  pass that left only such objects counted as finished, and nothing looked at them again until a node event or a new
  survey. Repair now wakes when the first is due (`RepairResult::retry_in`).
- **A register space no longer releases what another space claimed under the same author.** 0.8.1 to 0.8.4 have this
  fault. In 0.5.0 every space of a node wrote under the node's own id, and a store it wrote kept doing so after an
  upgrade. A claim does not say which space made it, so the collector took the register space's clock to answer for
  the other space's claims too, and freed objects that space still named. A space first written by 0.5.1 or later has
  an author of its own and was never open to it. Now, while a register space is open on the node, nothing claimed
  under a node's own id is released, nor under an author that another open space lists as well. Nor is anything
  released under an author not known to be a space's own. A node knows its own authors. It learns a peer's when the
  collector sees, as a head, a commit of that peer whose registers name another node than the commit's author. So a
  node gone or away for more than thirty days, which Dannan then forgets, keeps its claims. At its first open by 0.8.5
  a space that wrote under the node's id takes an author of its own, once, and logs a warning that names it. So does a
  space moved from Macha that has not written since: its author record looks the same as a node id's, and a new author
  is right in either case. Each node protects only itself, so the fault is gone from a cluster when every node runs
  0.8.5. Going back to 0.8.1 to 0.8.4 brings it back for what was claimed before. For a store that ran 0.8.1 to 0.8.4
  with a register space open, see "Finding a claim released wrongly" below.
- **Paid CONTROL debts leave the owed-copies journal.** Their frames stayed in it after the last was paid, and a version
  before 0.8.0 refuses a journal that holds one. They now go when the last is paid, or, with more than 1024 DATA debts
  held, by a later payment or at the next open; the open also takes out those 0.8.0 to 0.8.4 left.
- **The owed-copies journal no longer grows when nothing is owed.** A compaction that found no debt held failed, warned
  (`owed copies: compaction failed`) and kept the old journal, so debts that came and went one at a time grew it for
  good.
- **A disk read error no longer cuts a journal.** The claims journal, the claims ledger's own journals and the
  owed-copies journal took a failed read for the torn tail a crash leaves, and cut off every whole frame from there on.
  The claims in them were lost, and the collector could then free what they kept. The open is now refused, naming the
  path, the offset and the system's error, and the file is not changed; once the disk reads again, the next open finds
  everything. `dagda-migrate`'s rewrite of a journal under a new key had the same fault, and now stops the same way,
  leaving the old journal as it was.
- **A write the disk refused no longer takes later ones with it.** When the state disk was full, or a write or sync of it
  failed, the part of the record that got in was left in the journal. Once the disk took writes again the next records
  went in behind it and were acknowledged. The next open cut the journal at that part, and everything after it was lost:
  claims (the collector may then free the objects they kept), copies owed, and changes to the store's own tables, the
  reference counts and the packs that hold the heads' nodes among them. Every version from 0.5.0 to 0.8.4 has this
  fault. A journal now goes back to the end of its last synced record before it takes another. Where it cannot, each
  further write fails with `takes nothing until its disk does` and the system's error, and it goes on by itself once the
  disk does, with no restart. The records written together with one that failed fail with it. The heads' history file
  lost nothing at an open, but a head read back from it before the next restart could fail to be found; it has the same
  mend. The reference counts could also take one change twice after such a failure, with no restart, and so let go of an
  object still named. They are now counted again from the start instead, and also when an open has to cut their journal
  though the node had stopped cleanly, which is what a part left by an older version looks like (`reference counts lost
  changes they were said to hold`). **The other parts an older version left are still there after the upgrade: read "If
  a node's state disk was ever full" below.**
- **Every cut of a journal is logged.** One warning gives the path, the offset, the bytes dropped and the reason. 0.5.0
  to 0.8.4 said nothing when a frame's length was impossible or ran past the end of the file. A journal, and the heads'
  history, also says once when its writes begin to fail (`takes no writes`, with the system's error) and once when they
  are good again (`takes writes again`).

For the owner of a node that registers its own `ReachabilityProvider`: `generation()` and `known_generation()` must move
whenever the set of heads accepted does, a second head at the same generation included, and `known_generation()` is now
asked before each delete, so it must be cheap. The register spaces' own provider does both. The interface is unchanged.

Known faults, not fixed here:

- **A node restored from an older copy of its own state can lose writes it has acknowledged, without a log line**, in every
  version from 0.5.0 to this one. It numbers its commits on from the copy, and a commit under a number its peers have already
  seen from it is dropped when they meet, though the host was told it stands. Writes it made before the restore,
  acknowledged while the cluster was healthy, can be lost too, on nodes that were never restored, in register spaces as well: those go where
  it has made more commits since than it had made after the copy. So do not start a node from an older copy without this step.
  Before it first starts, put an
  empty file `author-chain-broken` in each directory under `heads/` of its state directory (`docs/guide/restore.md`).
  Tests on this version's code show both losses, and none with the file there; on 0.5.0, 0.7.0 and 0.8.2 fewer cases were run,
  with the same result, and other versions are not tried. A node that was only stopped or switched off is not affected. The fix is planned for 0.8.6.
- **Repair sends peers nothing that no inventory names.** On a host with no `ReachabilityProvider` registered that is
  everything but the DATA its open register spaces name. Such an object has the copies its write made, the second copy
  sent after it, the copies owed for it, retried every `owed_retry`, and whatever the host refills itself. A node still
  fetches back an object it has claimed and lost. Planned for 0.8.6.
- **A copy repair made is not collected on a host with no `ReachabilityProvider`.** Where a register names DATA and repair
  puts a copy on a node that lacked it, that copy carries no claim. When the register moves on, the other nodes free theirs
  after the grace and that one stays. It takes space; nothing is lost. Planned for 0.8.6.
- **Repair does not make lost CONTROL copies again.** Its survey covers DATA. A CONTROL object reaches a node when it is
  written, by the copies its writer owes, when the node reads it, or by its claim. A node whose disk was replaced can
  go on lacking a host's own CONTROL object that nothing there reads.
- **Give every node of a cluster the same extent size.** A node refuses an object pushed to it that is longer than its
  own extent size, and repair tries that push again without end, which takes the link's credit from other copies.
- **A lease's record never leaves the lease table**, as in 0.8.4 below.
- **A release or a claim of a lease that missed its majority can end a lease another node holds.** It stays on the node that
  made it and is offered again when the cluster heals. If another node has claimed the lease at the same epoch
  meanwhile, the earlier time wins, so that node can lose a lease it was rightly granted while it still works under it.
  The node that made such a release can also be answered `lost` when it asks again, though the lease is free. Found by reading, not by a test; nothing
  in Dagda acts under a lease, the collector included. A host: check `standing()` before each action, and read
  `docs/guide/leases.md`. Planned for 0.8.6.
- **A head that is being read, or that a notice names, is not kept for the reader**, and a notice can arrive before the
  current view has moved. Start again on a head that is not held, and read at the head the notice names
  (`docs/guide/registers.md`). Planned for 0.8.6.
- **While a register space is open on a node, what was claimed there under a node's own id is never freed**, deleted or
  not. This concerns stores 0.5.0 wrote, and an owner with a `ReachabilityProvider` that claims under the node's id:
  such an owner should open no register space beside it yet. A later release lets the owner answer for those claims.
- **After a restart, what a peer let go of is kept longer.** The collector frees it once it has seen a commit of that
  peer's own as a register space's head, so in a space nobody writes to it waits, and what a peer gone for good had
  claimed stays. 0.8.6 narrows this.
- **Do not change a node's id and keep its store, where 0.5.0 first wrote that store.** The id is the file `node-id`
  in the state directory: do not delete or replace it under a store in use. A node so changed on 0.5.1 to 0.8.4 went
  on writing under its old id, and its peers can take that id for a space's own author once no register it wrote under
  the old id is left. They may then free what its other spaces claimed under it there. A node that must have a new id
  starts with a new state directory, a new custody and an empty store.
- **History is not truncated on a node whose foreground work never pauses.**
- **A node whose state is older than a register space's tombstone window can bring removed keys back** if it has
  commits its peers never saw, and nothing refuses or warns. The state may come from a backup, or the node was switched off or ran cut off from its peers that
  long. The window is 30 days unless the host set another. Check the age before such a node meets its peers, and read
  `docs/guide/restore.md` before emptying it: that is right only when the peers hold everything, and what no inventory
  names the host must put back itself.
- **Damage in the middle of a journal is cut as a torn tail is.** A frame that does not decrypt, or whose length is
  impossible, ends the replay, and the whole frames after it go with it: look for the warning above. 0.8.6 is planned to keep them. A damaged node of
  the claims ledger, met while its journal is replayed, cuts that journal in the same way.
- **A commit whose deadline passed before it started says it may yet land**, though it will not. Evidence errs on the
  safe side here: read the head before trying again, as for any unfinished commit.
- **No status key says what a node owes.** A host reads `DistributedStore::owed_count` (DATA) and `control_owed_count`
  (CONTROL). An operator has the lines at the open, `N objects still owe copies` and `N CONTROL debts still owed`;
  neither appears when nothing is owed.
- **The survey's pacing reads the real clock.** After the inventory or this node's holdings change, the next survey
  waits twenty times the last one's cost, and that cost is measured on the process's own clock rather than the time
  source the node is given. No test drives this pacing yet. A test that steps the node's time cannot move it; one case
  did not see a new object while it stepped, and now runs with the pacing off. 0.8.6 is planned to measure the cost
  through the node's time source and test the pacing itself.
- **A node may hold a register head without the tree under it.** Found by reading the code, not yet shown by a test. A
  node that reads a head fetches the record from its writer, but the tree nodes under it come later, by the writer's own
  push. If the writer stops before that push, commits and reads at the other nodes that need one of those tree nodes fail
  with `tree node unavailable`. Nothing is written, and the commit's evidence says it did not finish. When the writer is
  back, the next attempt fetches the nodes and goes on by itself. If the writer is lost for good, nothing gives those
  nodes back. Such a commit was acknowledged by its writer alone, the known risk of a register commit at the
  `replicated` level. No acknowledgement counts a node that lacks the tree. Lease commits, the only ones acknowledged by a
  majority, have no tree. 0.8.6 is planned to stop a head being used for this node's own commits until its tree is whole.

Finding a claim released wrongly (0.8.1 to 0.8.4, in a store 0.5.0 first wrote, with a register space open): a release
that was wrong looks like one that was right, so only the owner of the data can tell them apart. Walk what your own
current heads name, on each node.

- `Context::Objects::copies` for DATA, or `Context::Control::copies`, with `held` at 0 and no node absent or
  unanswered: the object is lost. Write it again, or restore it.
- Held on this node, and `Context::Claims::retained` is false here: the object is there and nothing claims it. While
  the heads are fed to the collector it is kept all the same; otherwise it goes once the grace has run. Claim it again with
  `Context::Claims::retain`, under an origin that no space writes under and that your releases do not cover.

Nothing claims such an object again by itself. A commit or a merge claims only what it brings in, repair and reads claim
nothing, and an owed CONTROL claim is made under its old dot, which the release already covers.

If a node's state disk was ever full, or failed a write, **ask before restarting that node, on any version**. 0.8.5 keeps
the loss above from happening, but does not undo it: where an older version has left part of a record in a journal, the
first open cuts it there with what follows, by 0.8.5 as by any version before it. Until the node stops, its memory still
holds what that open would drop. 0.8.5 logs each cut with the path, the offset and the bytes dropped. 0.8.6 is planned
to keep what follows such a part.

For the claims, whose loss can end in a deleted object, a running node mends itself. It writes all its claims to their
ledger and starts a new `retention/claims.log` after 8192 claims and releases, at 4 MiB, or in a quiet moment once the
file holds 4096 records. So where `stat -c %w` on that file gives a time after the disk had room again, the claims are safe
over a restart. An earlier time, or `-`, proves nothing: leave the node running, and ask. The time says nothing of the
copies owed or of the heads' packs.

Coming from 0.5.0: the store opens as it is and nothing is converted. Opening is now refused in two cases 0.5.0 let
pass. The host does not start, and says why. The claims and the objects are as they were, but the other stores may have done
what every open does before the refusal comes (cut a torn tail, bring the accounting up to date):

- **A setting past what the store or the wire carries.** `pack_threshold` may be at most 128 MiB (134,217,728 bytes),
  `extent_size` from 1 byte to 128 MiB, and `retain_batch` from 1 to 1,000,000 ids. The error names the setting, its
  value and the limit: set it within the limit and start again.
- **A claims journal (`retention/claims.log`) holding a frame that decrypts and cannot be applied.** The message is
  `retention journal <path> holds a frame at offset N this version cannot read: <reason>; nothing was changed`. 0.5.0 cut
  the journal there, dropped every claim after it and logged `retention journal recovered path=... offset=... reason=...`.
  By reading the code, not by a test: 0.5.0 writes no such frame, in use or at a crash, and each of its starts cuts at
  one, so a store 0.5.0 has run on has none unless its claims ledger (`retention/ledger-data`, `retention/ledger-control`)
  is itself damaged. Before the upgrade, look for that line in the service's log: it means claims were dropped then. If
  the open is refused, do not go back to 0.5.0 on the same store, since it would cut the journal, and do not delete the
  journal: without its claims the collector may free what they kept. Keep the directory and restore the node from its
  backup. An empty disk is no substitute, since repair brings back DATA only.

0.5.0 can open the store again. It does not know `ledger/owed-copies.bin` and ignores it: copies still owed are not made
while 0.5.0 runs, and are taken up when a later version opens the store. After a refusal do not start it on that store.

Nodes can be moved one at a time. Tested: 0.5.0 beside 0.8.5, two nodes, each with a `ReachabilityProvider` and no heads,
each away once while the other wrote, and both collecting. Nothing named was lost. A node that was away does not receive
the CONTROL objects a 0.5.0 node wrote meanwhile, since 0.5.0 keeps no debt for them: fetch them with
`Context::Control::ensure_local`, as under 0.5.0. A roll with heads on was not part of this test.

Downgrade: a version before 0.8.0 opens the store once no copies are owed, DATA or CONTROL. A commit's claims on the
other nodes are made after the commit returns, so a node stopped straight after a commit owes one, even a node alone, and
both counts may still read 0 at that moment. So stop the writes, leave the node running until `owed_count` and
`control_owed_count` have both read 0 for a minute (what is owed is tried again every 30 seconds), and then stop it. If
the older version refuses (`owed copies <path> holds a frame at offset N this version cannot read`), it has changed
nothing: start 0.8.5 again, wait in the same way, and stop it. Run with 0.7.1, on a lone node: refused after a stop straight after a
commit, opened after the wait. From 0.8.0 to 0.8.4 such a return is not supported once a CONTROL debt has existed, paid
or not: open the store with 0.8.5 first. Going back to 0.8.1 to 0.8.4 brings the faults above back.

## 0.8.4: a peer cut off does not hold a heal

On Dannan 0.14.x. Contract version 8, unchanged. The library's package is `libdagda0.8.4`. No hosted system changes
anything. The tag 0.8.3 failed its package build on the fixture's fault below and was never packaged.

**Published for amd64 only; do not use it.** Its collector can delete what a register space or another space still
names, the faults 0.8.5 fixes. No arm64 package of it was released. Take 0.8.5.

Fixed:

- **Head convergence no longer waits for the rest of maintenance.** One thread ran both, and repair's availability
  survey waits up to 30 s for a peer cut off in the middle of it: no space converged meanwhile, so writes made in a
  split could be seen on the other side some 25 s after the heal, where the guide promises about 10 s (Lir's finding,
  in simulation). Convergence now has a thread of its own (`dagda.convergence`). What bounds the survey is unchanged.
  The same order and limit stand in a real cluster; it was not measured on one.
- **A peer that does not answer is waited for once a round, not once a space.** Each space paid for it in turn, about
  5 s each, so one peer cut off could hold eight spaces for 40 s.
- **A merge no longer waits for the peers to take its claims.** It did so holding the space's locks, up to 30 s for a
  peer cut off, and writes to the space waited with it. The replicator now delivers them, as it does a write's, so a
  peer may hold the merge before its claims.
- **A joiner's survey of the heads is bounded** by `ExchangeOptions::survey_call` (2.5 s), not by the call deadline. A
  joiner still founds nothing until every peer has answered; it asks again sooner.
- **A stop no longer waits for maintenance's calls to a peer cut off.** The availability survey's and the CONTROL
  fetch's calls were outside the stop's reach, up to 30 s.

Fixed, in `dagda::test_fixtures`:

- **A simulated call that is lost ends at its no-progress watch, as a real one does.** Dannan's simulated transport
  drops a call's watch, so a history push lost as a split began lasted to its 5 minute deadline in place of 2.5 s,
  and held that node's maintenance: the heal was then seen minutes late. `SimStore` now applies the watch itself, on
  the world's clock. A hosted system's simulated split and heal tests may have failed on it, as Lir's did, and three
  earlier hosted CI failures of Dagda's own heal tests (runs 47620544332, 47665050884 and 47944288220) fit it.

Added:

- `LLMS.yaml`, a map of the project for people and for software, linked from the README.
- A guide to restoring a node from a backup (`docs/guide/restore.md`): the step before it starts, the same in
  every 0.8 release, so that it repeats no commit number. A test holds it.

Known faults, not fixed here:

- **The collector may delete an object that a head the node has just accepted names.** It happens in a sweep already
  running, or while that head stands beside another that it has not yet been merged with. It takes an object
  that node has seen unreferenced and unclaimed for longer than `NodeOptions::garbage_grace` (30 days unless set), so
  a split or an absence longer than that, and the object's claim not yet arrived. Its bytes are lost only if no other
  node holds a copy. Earlier releases have it for writes; here it is slightly wider for merges, whose claims used to be
  tried first. Found by reading the code, not seen. Until the next release closes it, do not set `garbage_grace` shorter
  than the longest time a node may be away.
- **In every release with leases, a lease's record never leaves the lease table**, which holds 65,536 names for the
  whole cluster; past that every lease commit fails. `docs/guide/leases.md` says what is safe until the release that drops them.

## 0.8.3: a heal converges promptly (never packaged; take 0.8.5)

On Dannan 0.14.x. Contract version 8, unchanged. The library's package is `libdagda0.8.3`. No hosted system changes
anything.

Fixed:

- **A heal converges within the settle, not the backoff.** A maintenance run that failed on the burst of events
  that started it (a heal, where both sides' first runs can fail on each other's merges) waited out the 30 s
  backoff, doubling, when nothing arrived after it: register and head users saw the other side's writes minutes
  late (Lir's finding on 0.8.2, about 120 s). Such a run is now retried once the burst settles
  (`ExchangeOptions::convergence_settle`, 1 s), once per burst; a run that fails after its burst settled still
  backs off.

## 0.8.2: 0.8.1 as it was gated

On Dannan 0.14.x. Contract version 8, unchanged. The library's package is `libdagda0.8.2`. The library is 0.8.1's;
the tag 0.8.1 missed one test helper's fix, so its suite does not compile and it was never packaged. Take 0.8.2.

## 0.8.1: register spaces feed the collector (never packaged; take 0.8.2)

On Dannan 0.14.x. Contract version 8, unchanged. No hosted system changes anything: no client runs a collector,
and Dagda's runs always.

Fixed:

- **Register spaces feed the collector.** With no owner's reachability provider registered, the node skipped
  garbage collection, so an object a register had named and no longer named was never freed. Dagda now always runs
  the collector, over its own provider for the register spaces open on the node, unioned with the owner's when one
  is registered. With no owner, the DATA sweep frees only objects claimed here and fully released, and no CONTROL is
  swept. Status gains `dagda.gc.register_spaces`.

## 0.8.0: CONTROL objects and claims reach the nodes that were away

On Dannan 0.14.x. Contract version 8. The library's package is `libdagda0.8.0`.

Added:

- **CONTROL owed copies** (contract version 8; Ilmarinen's check 7). `Control::offer` reached only the nodes present
  when it ran, and `Claims::retain(control)` claimed only on them; a node away at the time never got the object or
  the claim, and nothing recorded it (repair restores only what a node already claims). An offer that reaches fewer
  than every node known, and a claim of scope `everywhere` or `every_node` made on fewer nodes than it seeks, now owe
  the rest, durably, in the owed-copies journal beside the DATA debts; the owed-copies thread pays them as the nodes
  return, the object offered and the claim made under the same dot and writer. A debt whose object this node no
  longer holds and cannot fetch is forgotten. Tests: `LedgerOwedCopies.AControlDebtSurvivesARestartUntilItIsPaidApartFromTheDataDebts`,
  `LedgerOwedCopies.ACompactionKeepsTheControlDebts`,
  `SimStore.AControlObjectOfferedAndClaimedAloneReachesEveryNodeWhenTheyReturn`.
- **`Control::copies`, the CONTROL copy count** (contract version 8), beside `Objects::copies`: every node present
  asked at once under one deadline; who holds it of every node known, who did not answer, who is not present, and
  whether this node still owes CONTROL copies of it. Synchronous and asynchronous forms.

Downgrade: a CONTROL debt's frame is new to the owed-copies journal, and a node older than 0.8.0 refuses a journal
holding one, paid or not. Corrected with 0.8.5: paying the debts is not enough, as was said here. A return from 0.8.0 to
0.8.4 is not supported once a CONTROL debt has existed; see 0.8.5.

Fixed:

- **A kept read buffer held an extent of the node's memory whatever its size.** A read from the node's own copy or
  its runtime cache leased `extent_size` (16 MiB) before it knew the object's size, and the buffer kept that lease to
  its last reader; a hosted system keeping buffers of small objects filled the node's retained memory with nothing
  reclaimable (Ilmarinen's piece cache). Once the size is known the buffer now keeps a lease of its capacity, taken
  before the extent is let go; refused, the extent stays. Test:
  `DistributedStore.KeptBuffersOfSmallObjectsHoldTheirSizeNotAnExtent`, and
  `AReadHoldsItsClassMemoryUntilTheLastReaderLetsGo` now expects the buffer's size.

Testing:

- **The gate of record skips nothing.** Earlier gates on the build machines reported 71 skips: 68 cases that read Macha's
  real state, whose fixtures were not there, and 3 that fault a directory through its permissions, which root
  ignores. All 71 pass when they can run. `tools/ci.sh` now fails a step run with `DAGDA_MACHA_FIXTURES` that skips
  any case, and runs the 3 permission cases again as `nobody` when the suite ran as root, in GitHub CI as well.
  GitHub CI never gets Macha's fixtures, so those cases still skip there.
- **`HeadsExchange.FailedConvergenceRetriesOncePerBurstOfEvents` raced a retry's settle.** It stepped the clock
  once past the settle, then waited on real time; a trigger noticed after that step restarted the settle, as a
  change within a burst should, and nothing moved the clock again (5 failures in 10 on a Pi). The wait now keeps
  stepping, stopping at 3 s, well short of the 30 s backoff. The test alone changed.

## 0.7.1: the stop test no longer races maintenance's backoff

On Dannan 0.14.x. Contract version 7, unchanged. The library's package is `libdagda0.7.1`. 0.7.0 with one test
fixed, and nothing else; the library's code is 0.7.0's. 0.7.0's packages were never built: its hosted package run
failed on this test.

Fixed:

- **`HeadsExchange.AStopIsNotHeldByMaintenanceWaitingOnASilentPeer` raced maintenance's retry backoff.** A repair
  of a peer that refuses the commit fails, and the next is due a doubling backoff later (`retry_backoff`, 30 s at
  first). The test gated the peer's probe after the write on a real clock, so the gate had to be in place within
  about a second of the write; on a slow runner it was not, and the next probe came a minute later, past the test's
  15 s. Proved on a Pi by a 3 s pause before the gate (2 of 2 failed, the probe arriving 58 s later). The test now
  steps the node's clock past the longest backoff once the gate is in place, so the next repair's probe is the one
  held, whatever the runner's speed; the 15 s and every assertion are unchanged. The store's behaviour is as
  designed: repair to a refusing peer is retried with a doubling backoff.

## 0.7.0: on Dannan 0.14.0 and the stack's Boost 1.92.0

On Dannan 0.14.x. Contract version 7, unchanged. The library's package is `libdagda0.7.0`. 0.6.1's code on a new
Dannan minor, and nothing else.

Changed:

- **Dannan 0.14.0** (`find_package(dannan 0.14.0 CONFIG)`; Debian `libdannan-dev (>= 0.14.0), (<< 0.15~)`). A data
  lane's reassembly that fills the node's memory ledger now pauses that lane and leaves the reassembly reserve to the
  control lane, so bulk transfers no longer drop a node's control session (Ilmarinen's live cluster). Dannan charges
  a data lane's reassembly to `MemoryOwner::bulk_frame`, and control-lane reassembly to `rpc_frame`, as before.
- **The stack's Boost 1.92.0**, from `dannan-boost1.92-dev` under `/opt/dannan/boost-1.92.0`, which Dannan's package
  configuration finds for Dagda; Dagda names no Boost of its own. A system that links Dagda builds against the same
  Boost.

## 0.6.1: a majority write no longer skips a healed peer, and a silent peer no longer holds a stop

On Dannan 0.13.x. Contract version 7, unchanged. The library's package is `libdagda0.6.1`. 0.6.0 with two fixes
found by its hosted CI, and nothing else.

Fixed:

- **A majority commit made soon after a heal skipped the healed peer.** A peer whose commit call had stalled stayed
  set aside for `dead_after` even after the cut healed, so a commit in that window was offered only to the others and
  could land without it. A majority offer now asks a peer set aside for a stall. Test:
  `HeadsCaughtUp.AMajorityCommitIsOfferedToAPeerSetAsideForAStall`.
- **A peer cut off in the middle of a history push held maintenance, and the node's stop, for `call_deadline`** (5
  minutes), while maintenance held the space's mutation lock. Each entry a push sends now ends when it moves no data
  for `survey_call`, and a peer that answers nothing is set aside for `dead_after`; a large entry still moving keeps
  its full deadline. A node's stop answers the head exchanges' pending calls before it joins maintenance. Tests:
  `HeadsExchange.AHistoryPushToAPeerThatAnswersNothingEndsAtTheSurveyBound`,
  `HeadsExchange.AStopIsNotHeldByMaintenanceWaitingOnASilentPeer`.

## 0.6.0: owed copies and the copy count, the caught-up signal, and no peer holds a commit past its bound

On Dannan 0.13.x. Contract version 7. The library's package is `libdagda0.6.0`.

Added:

- **Owed copies and the copy count** (contract version 7; Ilmarinen's live cluster, the maintainer's decision,
  2026-12-03). A DATA write, at any level and for any hosted system, that ends with a member of its replication set
  holding no copy (dead, cut off, or failing its put) while a copy landed somewhere records the object in this
  node's owed-copies record (`ledger::OwedCopies`, `state/ledger/owed-copies.bin`, a sealed journal under the
  node-local key) before it answers. A thread of its own, `dagda.owed-copies`, pays the debt: woken by a node
  joining or coming back, and every `DistributedStoreOptions::owed_retry` (30 s), never by the write itself (its
  own calls may still be in flight, and prompt replication follows it), it copies the object to each present
  member of its set that lacks it, and forgets it once every member holds it, or once it is gone
  everywhere. The record survives a restart, so an object written on a node alone reaches its peers when they
  return and is read after its writer goes. `Context::Objects::copies` asks every hosting node present at once,
  within its deadline, and answers who holds the object, who did not answer, which members are not present, how
  many copies the store keeps, and whether this node still owes some. Guide: Objects, "Copies owed and counted".

- **A lease's release, take-over and own window** (contract version 6; the maintainer, 2026-12-01, for Lir's client
  ids and wills): `Context::Leases::release` lets a standing holder go, writing no holder at the next epoch so the
  next acquire anywhere takes it at once; `Context::Leases::take_over` takes a present holder's lease at epoch + 1 on
  the caller's word, fencing the old holder; `acquire` takes an absence window for that lease in place of the node's
  ten minutes. All majority commits. Guide: Leases.

- **The store's health as Dannan readiness checks**, pushed when it changes and never polled: `dagda.data` (no
  DATA backend online: not ready; one offline or the pool full: degraded), `dagda.durability` (a durability barrier
  failed in this process: degraded) and `dagda.control` (degraded while the CONTROL store's last put was refused for
  room, ready again on the next put that fits). The pool's `health_changed` signal and `durability_failed()`, and
  `LocalStore::space_refused()`, carry them.

- **The caught-up signal** (contract version 5; `TODO/2026-12-01-caught-up.md`, the maintainer's rulings of
  2026-12-01): per space, `Context::Heads::caught_up` and `Context::Heads::watch_caught_up`, answering
  `CaughtUp {caught_up, peers_compared, behind, unheard, at}`. A node is caught up when its committed head covers
  its holding peers' heads; a majority space needs a majority of its active holders covered, this node counted, and
  any other every one. `Freshness::table` answers from what the peers last reported, at once when none is stale;
  `Freshness::fresh` asks every holder at the call and covers any head a majority accepted before it, read after
  write across nodes. The watch posts both edges. It is built from the notices, adverts and roster events that
  already arrive, kept only while watched or asked, one asynchronous ask per stale peer, coalesced and floored at
  `ExchangeOptions::caught_up_min_interval`; nothing blocks or polls. Guide: Caught up; example:
  `examples/caught_up.cpp`.

Fixed:

- **A majority commit is no longer held by a peer that takes its offer and never answers** (Ilmarinen's finding,
  2026-12-02). The offers went to the peers one at a time, nearest first, each bounded only by the call deadline,
  so a peer cut off by a split held the commit for minutes when it was asked first. Every active peer is now offered
  it at once, each offer bounded by `ExchangeOptions::majority_offer_call` (2.5 s); the first majority answers and
  the offers still running are cancelled.

- **No survey of the peers' heads is held by a peer that never answers** (the maintainer's decision, 2026-12-02).
  A converged read, maintenance and a lease acquire's reads asked the peers one at a time, each bounded only by the
  call deadline. Maintenance does so under the space's mutation lock, so under a split a commit on that space waited
  on the cut peer: the caller's deadline answered, but the commit ran on, and the node's stop waited on the
  maintenance thread. Every peer is now asked at once, each bounded by `ExchangeOptions::survey_call` (2.5 s); a peer
  that misses it is surveyed again on the next pass.

- **A caught-up true moves the current view to the head it covered** (Ilmarinen's note, the maintainer's decision,
  2026-12-02). After a majority commit, a fresh `caught_up` on another node could answer true while that node's
  current view, which a read at none uses, had not yet taken the commit. A true answer or notice now moves the view
  to `at` before it is posted (`heads::Space::follow`).

- **A peer's history push no longer waits on the network in its handler** (Ilmarinen's cut=2 finding, the
  maintainer's decision, 2026-12-02). Applying a pushed delta that lacked a tree node fetched it from the peers one
  at a time, each bounded only by the metadata call deadline, inside the message handler: a cut peer held the
  handler, and the commit and offers waiting behind it, for five minutes; a commit or read that lacked a node did
  the same on the caller's work. A space's missing tree node, whoever needs it, is now asked of every peer at once
  and the fetch waits `ExchangeOptions::tree_node_call` (2.5 s) at most
  (`DistributedStore::ensure_control_local_within`); a node not fetched in time fails that import, commit or read,
  and the next pass or the caller asks again. Maintenance's import of a head from its holders and its
  certificate's witnesses, also under the space's mutation lock, asks them at once within `survey_call` and
  imports only from those that answered, each call of the walk within `survey_call` too; its history push asks the
  peer what it holds within `survey_call`, and a peer that does not answer ends the push and is set aside for
  `dead_after`, as a peer that stalls on a commit call is.
  A history push, a commit offer and an acceptance are no longer applied in the message handler at all: each is
  queued for the head spaces' own handler thread, `dagda.heads.handle`, and answered when it ends (Dannan's
  deferred answer), so the io thread that delivered it never waits on a tree-node fetch (the maintainer's decision,
  2026-12-03). One thread keeps a peer's pushes in the order they arrived; at a stop, what is still queued is
  refused and asked again by its peer.

- **A node accepts a peer's head only holding the tree nodes it introduced** (finding 1d, 2026-12-03). A commit
  offered as a whole body, the fallback when its delta cannot be pushed, carries only its tree's root: the peer
  stored and accepted it holding none of the nodes the commit wrote, and was counted among its holders, so with
  the committer cut off no node it could reach had them and the next commit there failed "tree node
  unavailable". Before it answers an acceptance, a node now brings here every node the head introduced over its
  parent (the whole tree when it lacks the parent), each fetched within `tree_node_call`, and answers no when one
  cannot be had (`heads::Space::hold_introduced`). Every node of a tree is then on the majority of the commit that
  wrote it, so any one node of three may go.

Documented:

- The API reference now covers `store/object_id.h`, `store/durability_ticket.h`, `store/remove.h`,
  `store/distributed_store.h`, `heads/spaces.h`, `heads/record.h` and `heads/codec.h`, on the docs gate (Doxygen,
  warnings as errors).
- The registers guide states how soon nodes converge without a host's read (Lir's question, 2026-12-02): a pass
  of maintenance after a peer's advert or a roster event, a failed run retried within `convergence_settle` and at
  most `convergence_max_delay` after the first event, else after `retry_backoff`. A SimNodes case heals a split
  between two writers with maintenance on and checks the loser's watch and `changed()` show the winner.

## 0.5.1: bounds on what peers and disks hand a node, and three holes the registers found

A patch on 0.5.0, on Dannan 0.13.0 (from 0.12.2: a new minor, `libdannan0.13`, which a host moves to with it, as
one Dannan runs in a process). Dagda needs 0.13.0's TimeWait fix: a wait's poll raced its cancel on a
multi-threaded io_context, seen by TSan from a call watchdog's stop. From Dannan 0.12.3, which it also carries, a node
refuses a cluster CA or node certificate whose key is not ES256 or Ed25519, as Dannan dropped RSA; Dagda's own
certificates were always ES256. Nothing Dagda calls changed with 0.13.0's lenient decoding or new defaults. The
formats are unchanged. The contract is version 4, adding two reads;
versions 1 to 4 are all served, so a host built against 1 to 3 runs unchanged. The SONAME is the whole
version, so a host rebuilds against `libdagda0.5.1`.

Added (the maintainer, 2026-11-30, from a hosted system's ask):

- **An owner reads its own tree** (contract version 4): `Context::Heads::lookup` (one key) and
  `Context::Heads::list` (a page under a prefix, after a cursor, bounded by operations and the deadline), with the
  owner's `Tree<Value>`, at the current view or at a named head. They read through the space's own node store, so
  a node not held here is asked of a peer, on the spaces' thread, and complete on the caller's executor, never
  inline, by the deadline. Before, an owner of a tree-shaped space could diff two heads (`changed`) but not read one.

Fixed, from the 2026-11-29 audit of the tree (`TODO/2026-11-29-nanny-audit.md`, section D):

- A peer's trie diff is checked and bounded: a record outside the prefix asked, or out of order, fails the diff
  with that peer, so a peer can no longer claim to hold objects it lacks and hide them from repair; and the
  prefixes one peer may make the node ask are budgeted (`AvailabilityOptions::diff`, 2^24 by default).
- A journal frame that authenticates but that this version cannot read refuses the open, naming the file and the
  offset, rather than truncating it and every claim after it. A torn or unauthenticated tail is still truncated.
- A release, a prune or a claim of any size is split into frames or messages the format and the peers accept.
- A register's child sequence is read no further than its count, its levels strictly descending; a clock with
  more origins, or a tree key longer, than a reader accepts is refused when written.
- A store configuration the format cannot read back is refused at construction: an extent larger than the wire
  carries, or a pack threshold past the pack payload limit.
- The epoch fence is bounded (`EpochFenceOptions::max_names`); a far-future `scrub.next` is capped at one interval.

Fixed, from a hosted system's tests on the simulated cluster (2026-11-30):

- A register map reads on the node's clock: `list` and `changed` stopped at once under an injected clock (the
  SimNodes fixture, a stepped test clock), visiting no key.
- The first commit into a new space under a split no longer waits on the peers cut off: a founding node asks its
  peers for their heads all at once, each for `ExchangeOptions::founding_survey_call` (2.5 s). A joining node keeps
  its complete survey.
- A node stops promptly in a split: a stopping store cancels the calls it is waiting on, where a stop waited up to
  the five-minute call deadline on a peer cut off.
- A node with no author record (a new node, or one whose replica state was lost) authors its head commits under
  a fresh random id, never its node id: continuing under the node id from sequence 1 could reissue a dot that
  existed on peers it could not reach. Its node id stays among its past author ids.
- A register's version names the node that wrote it, as the order is ruled ((stamp, node id)). It named the commit's
  author, which was the node id only until a node's author chain rotated; with the fix above it never is.
  `MutationContext::node` now gives an owner the writing node's id, apart from `dot.author`.

## 0.5.0: the register map, head-backed leases and majority commits, on Dannan 0.12.2

A minor on Dannan 0.12.2 (from 0.11.1). The contract is version 3; versions 1 to 3 are all served,
so a host built against 1 or 2 runs unchanged. The SONAME is the whole version, so a host rebuilds
against `libdagda0.5.0`, and it needs `libdannan0.12` (0.12.2 or later).

Dannan 0.12.2 is required, not 0.12.1: its transfer pool, at its bound, displaces smaller idle
buffers for a returning one. Before it, the pool filled with idle frame buffers under repair and
freed 16 MiB extent buffers to glibc instead, so a node's memory still crept with what repair moved,
as 0.4.0 meant to end (`StoreRepair.RepairHoldsNoMemoryOnceItsWindowDrains` failed about half the
time on 0.4.0's own Dannan 0.11.1; it passes 16 of 16 on 0.12.2).

Added:

- **The register map (D6), through `Context::registers()`** (contract version 3): a head space of
  keyed registers, each version ordered by (stamp, node id). Stamps come from Dannan's hybrid
  logical clock by default, and a peer's head is admitted at acceptance by its highest stamp, so a
  node whose clock is out of bounds is refused rather than merged. Calls: `open`, `commit` (all or
  nothing, with conditions that answer the register found when refused), `get`, `get_register`,
  `list` with a cursor and budget, and `changed` between two heads.
- **Reads at a named head:** `get_at`, `get_register_at` and `list_at`, and every read now names
  the head it was at (`at`). A host loads at one head and follows `watch()` notices from it with
  `changed()`, exactly.
- **Head-backed leases (D5):** `Context::leases()` keeps its records in one head space, `lease`,
  that every node opens at start, merged by the lease order (epoch, then the earlier claim, then the
  lower node id). What a caller gets is now cluster-wide and survives a restart. Only a node with
  heads off keeps them in its own memory.
- **Majority commits** (the maintainer, 2026-11-29): `SpaceSpec::majority` makes a space's commit
  return only once a majority of the active nodes hold it, otherwise throwing
  `heads::CommitNotReplicated`; `Space::confirm_majority` asks it of one commit. The lease space
  always asks: a claim is taken only once a majority holds it, so it outlives its holder and the next
  taker raises the epoch.
- **The SimNodes fixture** (`dagda/test/fixtures/sim_nodes.h`, installed): a Dagda store on each
  of Dannan's simulated nodes, with `run_paced` to step the world. Runs are functional, not yet
  exact replays: Dagda's own threads still run in real time.
- **Documentation:** a Doxygen comment on every public declaration of the headers this release
  adds or changes, built with warnings as errors (a `docs` target and CI step); guides for
  registers, leases and simulated testing; examples built and run by the tests.

Fixed:

- A deadline wait is cancelled when its call answers, and the status timer's at the stop, so none
  polls a node's clock after the node has gone.
- A node built in one part sends nothing through Dannan before its Dannan node starts.

Known limits, for later work:

- A register write fenced by a lease's epoch holds only on the committing node's view: two nodes
  that have not yet folded can both write, and the fold keeps the later (stamp, node id). A
  cross-node condition checked at acceptance is still to design.
- A register's expiry is judged on the wall clock for both stamp kinds.
- Leases have no release call yet; a lease ends by its holder's absence.

What a host does on adopting 0.5.0:

- Build against Dannan 0.12.2 or later (`find_package(dannan 0.12.2 CONFIG)`, `libdannan-dev
  (>= 0.12.2)`), and rebuild against `libdagda0.5.0`.
- A node that takes leases needs a majority of the active nodes present: two nodes need both.
- Under the SimNodes fixture, use the contract's asynchronous forms with the world's executor and
  step with `run_paced`; a synchronous call blocks the thread that moves the world.

## 0.4.0: on Dannan 0.11.1; repair holds no memory once its window drains

A minor on Dannan 0.11.1 (from 0.9.2), carrying 0.3.3's fix. The contract is unchanged. The SONAME
is the whole version, so a host rebuilds against `libdagda0.4.0`, and it needs `libdannan0.11`
(0.11.1 or later).

Fixed: after 0.3.3, a node's resident memory still grew with what repair moved (a live node of 8 GB
reached about 1.5 GB), held by glibc in its per-thread arenas rather than in use. The case
`StoreRepair.RepairHoldsNoMemoryOnceItsWindowDrains` measured 400 to 600 MiB held with 2 MiB in use;
it now holds within four extents of where it began, round after round. What changed:

- An extent is served and stored in one buffer: read and opened in the reply, sealed in the request
  or the reply that carried it, with Dannan's in-place AES-GCM. A serve or a store held three
  buffers of the extent before.
- Every object path takes its buffers from the node's transfer-buffer pool (Dannan's
  `Context::buffers()`) and gives them back, so blocks of an extent's size are reused rather than
  freed to glibc, whose sliding mmap threshold kept them in per-thread arenas. Dannan 0.11.0 and
  0.11.1 do the same on their side: a message reassembled at exactly its size, its frames pooled,
  and every payload it drops given back.
- Repair's window stays under the pool's bound less four extents, so nothing it moves is freed for
  the bound.

Also from the 0.4.0 line: sanitizer builds take Dannan's one switch, `DANNAN_SANITIZE`, for Dagda's
targets and the Dannan they link; each subsystem has a fuzz target on Dannan's harness; a wrap advert
whose certificate key does not decode is refused, not thrown.

What a host does on adopting 0.4.0:

- Build against Dannan 0.11.1 or later (`find_package(dannan 0.11.1 CONFIG)`, `libdannan-dev
  (>= 0.11.1)`), and rebuild against `libdagda0.4.0`.
- Set no allocator variable for Dagda (no `MALLOC_MMAP_THRESHOLD_`, no `MALLOC_ARENA_MAX`): none is
  needed. A setting kept for another reason may stay.
- Size Dannan's `NodeConfig::transfer_buffers_bound` (256 MiB by default) to the memory the node
  can keep for transfers. Repair's window follows it: at most the bound less four extents, and at
  most `RepairOptions::max_window_bytes`.

## 0.3.3: repair's memory is bounded whatever its link estimate says

A patch on 0.3.2, on Dannan 0.9.2, for a node that was killed for memory during repair (a
live node of 8 GB, 2026-11-21). The contract is unchanged. The SONAME is the whole version,
as for every release, so a host rebuilds against `libdagda0.3.3`.

Fixed:

- Repair's estimate of the link could jump a thousandfold. A sample was taken at each window's
  worth landed and reset the span it measured, so a transfer still in flight landing just after
  was taught as an extent over microseconds: on a 10 MiB/s link the estimate reached 20 GiB/s.
  A sample now spans from the window leaving empty, never cut short. However a sample is taken
  (writes and reads teach the estimate too), it raises the estimate at most fourfold at once and
  never past 10 Gbit/s.
- Repair's burst, five seconds of that estimate, bounded what one step reads, so the bad estimate
  let a step read about 100 GiB. `RepairOptions::max_window_bytes`, 256 MiB by default, now bounds
  the burst whatever the estimate.
- A push step read every object it planned before sending any. It now sends each object as it is
  read, so a step holds one object's read bytes at a time beside what Dannan's outbound queue holds
  (at most 128 MiB a peer connection).

What a host does on adopting 0.3.3:

- Set `RepairOptions::max_window_bytes` from its memory budget. It bounds the bytes repair has in
  flight; resident, that is the window in the outbound queue plus about one extent being read.
- Remove any repair bandwidth cap (`max_bandwidth`) set only to stop this. Keep one set for its own
  reason.
