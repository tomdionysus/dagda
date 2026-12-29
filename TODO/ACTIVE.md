# Dagda - Active Work

Last updated: 2026-12-28 (UTC). `COMPLETED.md` is the record; `README.md` says what each dated design file is and its state.
The maintainer: complete the TODO autonomously, flag him for the apt upload. Every hosted system gets up to date on Dannan and
Dagda; nothing outside the 0.8.1-to-0.9.0 line starts (2026-12-07).

## Resume here

**Now (29 December, 01:45Z).** The late claimer is written whole on `feature/space-references` (local tip `2842705e`, not pushed; the breaks run on `6dfa7c90`, the last commit being docs only). All fourteen of the first run's reds that were not due are settled; every one was a fault of its test's setup but the clocks' key order (`8d1ef21c`). What stays red is the six due. Counts in `COMPLETED.md`.

Running: the 47 breaks on build-host-2 (claim `lanes`), four filters one after another by `all.sh`: `late` (34), `past` (1), `migrate` (3), `memory` (9). Results in `breaks-out/*.out`, `all.exit` at the end; the script puts the sources back itself. Read each: a break with nothing new red is a guard with no test, and gets one. Then release the claim and report to the coordinator.

*Read so far (01:42Z, tree `6dfa7c90`):* 35 of the 38 in `late`, `past` and `migrate` are caught by a case or more, and 6 of `memory`'s first 6. **Three were caught by none**, and their guards are strengthened in `2842705e`, not yet compiled:
- `m-deleting` (a claim on a copy that a delete has marked) and `m-late` (a sender that gave up): no case drove `RepeatHere::make` there. New: `StoreRepeatHere.MakesNoClaimOnACopyMarkedForDeletion` and `.MakesNothingOnceItsSenderHasGivenUp`.
- `p-made` (claims that went with a copy are sent again): `NodeDeclaredSpaces.TheClaimsMadeWithAPlacedCopyAreNotSentAgain` (id 137) could pass before the copy was settled. `claims_owed().behind` names a member walked or already missed, never one whose claim is still on its way (`ClaimDebts::lacking`). So its green of 28 December proved nothing. It now waits for a claim made here while the copy was on the wire, which must follow alone.

Next on build-host-2, once `all.exit` is there: compile the tip; the red of `StoreRepair.ACopyWhoseClaimsAreOverThereIsAskedOnceASurvey`; the three strengthened cases green, then each red under its break.

The fourteen, cause and mend:
- *A fault in the product, one:* `LedgerDeleteRecords.AClockOfEveryAuthorADeleteMayNameIsKeptWhole`. The numbered keys differed only in their last byte, so the trie built leaves at depth 32, which `decode` refuses (ledger/object_trie.cpp:250). The number and the page now go lowest byte first (`clock_key`). The format was never released.
- *The tests' gate, four:* `HeadsExchange.*`: the reader is meant to take no push, and now refuses `repeat_claims` too, since a commit's CONTROL comes with its claims.
- *The tests' setup, five (ids 97, 103, 104, 136, 138):* the member never claimed its copy, and a node with no owner collects only what was claimed there and released. A first commit's claim now lands before the gate (`claim_on_b`), as in id 96.
- *The wrong message counted, one (id 140):* a CONTROL push goes by `repeat_claims`.
- *Id 100:* the test refused the notice and every head read, but the member still learned of the newer generation from the roster's advert, so it rightly kept the copy (`kept_referenced`). Its twin 102 passed by a race. The writer now adverts under a name the member does not read (`generation_advert`), and the failure text gives the removal's `why`.
- *Id 137 (and 104):* one repair pass was run where the working case loops until its survey has found the member short. Now looped. 137 had a second fault: "nobody is behind" is also true before the owed lanes' first pass has founded its record, so the founding walk came after the count was taken, two messages, one naming the object. Seen by a trace (old check passed, walk not ended, then the two). The case, and `MemberPastTheClaim`, now wait for that walk's end (`6dfa7c90`).
- *`SimStore.ACopyPlacedByANodeStoppedBeforeItsClaimIsClaimedAfterTheRestart`:* a copy the node sends itself now carries its claim, so the gap is gone there. The case now uses a durable write's own copy, which goes plainly and is claimed after. To name to the coordinator as a changed setup, not a changed assertion.

*Who it touches (searched 28 December, the trees as checked out, other branches not):* no code of Lugh, Lir, Macha, Mimir, Ilmarinen, Tir ML, Fintan or Epona opens a node-local space; Lugh plans two (its audit log, its replay caches) and Mimir a log. Put to the coordinator with the proposed refusal, 23:44Z; no code before the answer.

*A finding by reading, its red test next (28 December): repair sends a copy again at every step to a member that said its claims are over.* `send_now` (distributed_store.cpp:6714) counts a copy landed only when it is `held`; `over` marks the plan `failed`, `finish_push` (:6207) puts the object on `redo`, and the next step sends the whole object again (:7003), for as long as a copy is here. Bytes for nothing, nothing unsafe. CONTROL (`push_control_to`), prompt copies and owed copies already take `over` as an answer.
- *Test, red first (written, `892b0575`, not yet run):* `StoreRepair.ACopyWhoseClaimsAreOverThereIsAskedOnceASurvey` (store_repair_test.cpp): three nodes, two copies kept, an object ranked first here, claimed here; the second owner answers `repeat_object` with `over` from an `interpose`. Ten `landed_step`s over the same lists send it once and end complete; the third node is sent nothing; a new survey's lists ask once more.
- *Mend:* a set `let_go` of (peer, object) beside `RepairState::pushed`, with the same life (one survey's lists, cleared at :6451). Such a member counts toward the planned copies, so no node past the owners is sent one, but never as a keeper, so no copy here is dropped for it.

*Latent, found on the way:* `ObjectTrie::build` can write a leaf at depth 32 that `decode` then refuses. Hashed object ids never reach it. A refusal by name at the write would not change the format; not scheduled.

Then the breaks, `build/scratch/lateb/` (`breaks.py`, 47, all matching the tree; `lateb.sh`), in four runs by filter:
- the default filter: `j-*`, `m-*`, `d-*`, `p-owed`, `p-made`, `p-prompt`, `p-control`, `c-*`, `u-*`. Cases 98, 99 and 102 guard what must still be paid, and are to be seen red under `j-anynumber`, `j-names` and `d-anynumber`;
- `StoreMemoryWait.*`: `w-*`;
- `OwedPast*`: `p-silent`;
- `Migrate*`: `g-keep`, `g-lost`, `g-changed`.
No break yet for the error at the open where a class never fits (node.cpp ~:606).

*A finding by reading, no test yet (28 December): a node-local space takes a commit that names a CONTROL object nobody holds.* `NodeLocalClaimBarrier` (heads/spaces.h:76-88) answers every DATA object unheld, so a commit naming one is refused, but answers every CONTROL claim "recorded, none absent" (:85). That is right for the tree's own nodes, which are in the space's pack; it is wrong for a CONTROL object that a value or the head itself names, which gets neither a presence check nor a claim (heads/space.cpp:916-925). *Read since (28 December, 23:25Z), by reading only:* a node-local space's commits make no claim in the shared ledger at all, so nothing there holds a CONTROL object its values name, held here or not. The barrier's own comment gives the reason DATA is refused: a claim under a node-local dot would have nothing to release it. The same holds for CONTROL. So the mend is not a presence check: **any CONTROL object a value or the head names beside the tree is refused by name, held or not**, telling those (`introduced.brought`) from the tree's own nodes, which the space's pack keeps. Red tests first: one object held here, one held by nobody, and a plain commit of tree nodes alone still taken. Still to read: that `brought` never lists a tree node; whether any user's codec names CONTROL in a node-local space. To the coordinator before code.

Next, in order (the first two are done):
3. The owed lanes, on `feature/space-references` after `d68ae862`, **local only, not pushed until green**. *Seen red without them* (19:33Z, `COMPLETED.md`): five of six `OwedPast*` cases, by their own assertions. The sixth, `OwedPastASilentCheck.AnObjectNeverAnsweredForDoesNotHoldBackTheRest`, is green without the lanes: it guards a fault only lanes could bring, and the `cursor` break turned it red. Green on `b75b9b42`, all seven lane cases; all seven breaks turned their own cases red. Reported to the coordinator, the three mended test faults by name. Next: a break for each guard of the memory waits.
4. `claim_placed`'s serial step: **compiled, green.** Its case `OwedPastASilentClaim.ACopyReachesTheOtherWhileTheClaimsOfOneThatLandedGoUnanswered` (`4e6defb9`) is green on `b75b9b42`; still to be seen red, on `941f706e`. The owed thread now only sorts the copies that landed and gives them to their peers' lanes (`claim_placed_on`); a lane keeps `placed_claims` at most, and past that the member is walked.
5. The collection rule (below). The late claimer's design is settled, the claim that names no space included ("A claim that names no space", below; the coordinator: "Build it"); its message, coverage, judge, handler, and the delete's record with its wiring and tests (`35ac34c7`) and its senders are written and being compiled, **no case run yet**; the 27 breaks its guards must be seen red under are ready (`build/scratch/lateb/`: `breaks.py check` proves each still fits the tree; `lateb.sh` runs the unbroken tree, then each named break, and lists the cases red only under it). It began with the senders, then the migration tools. While the build runs: its message and its red tests. **In hand first: a read's wait for memory**, for the eight `StoreMemoryWait.*` cases (design: "A read's wait for memory" in the Decisions). Written with its guide (`750e0cbf`, local), compiled; its eight cases are green on `b75b9b42`. A ninth, `StoreMemoryWait.AStopEndsTheWaitForMemory` (`8619f7d0`, not compiled): nothing tested that a stop ends such a wait. A break for each guard is ready, nine of them (`w-*` in the same file, run with `FILTER='StoreMemoryWait.*'`), none run.

6. **Straight after the collection rule, a change of its own inside 0.9.0: all crypto behind injected ports** (the maintainer's P0 order; placed by the coordinator, 28 December). Every sealed ledger and the kept proofs file seal and open through the injected suite, their nonces from an injected random source. The bytes on disk do not change. Direct calls of Dannan's `aes_gcm_seal` and open today, by search: `heads/sealed_file.cpp`, `ledger/sealed_journal.cpp`, `ledger/unreferenced_since.cpp`, `store/sealing.cpp` (the objects themselves), `migrate/retag.cpp`, `migrate/legacy_v18.cpp`. Red tests first: `test/contract_ioc_check_test.cpp` fails on a direct call from outside the root and the adapters; files written before the change still open. To read then: where each nonce comes from today, and what the injected call costs on the object path.
   Then, its own change too: the new envelope and the pass that seals migrated data again ("GCM nonces", below).
7. **After that, inside 0.9.0 (the coordinator's order, 28 December): the survey's memory must not grow with the store.** Today a peer that holds nothing gets a list of all it lacks: 32 MiB held and a peak of +103 MiB at 1M objects, so about 1 GB at 10M. Page it: memory bounded whatever the object count, with a test that the peak stays flat from 1M to 10M, or a bound stated and enforced. The up to three lists kept for each peer count in it.
8. **Before the joint upgrade run: the survey measured on a cold page cache and over a real link.**

**GCM nonces: two findings (28 December, by reading; both accepted by the coordinator; the order is just below).** No counters: every direct seal but the migration's draws 12 random bytes. Bound 2^32 seals per key.
- *Domain key* (shared by every member, never rotated, so counted over the whole cluster): `store/sealing.cpp` :23, :34, :39 (once per copy written), `heads/replica.cpp` :1031 (each history frame) and :2629 (checkpoint), `heads/cache_seed.cpp:44`. *Node-local key*: the other heads files, `heads/node_pack.cpp:210`, `ledger/sealed_journal.cpp:70`, `ledger/unreferenced_since.cpp:59`. To trace: `heads/own_files.cpp` :149, :207. DurableStore (a key per file) and the wrap (a fresh key) go through the suite.
- *1. The domain key can pass the bound*, and nothing warns or refuses; the status counts only since the node opened. 2^32 is 1.4 years at 100 seals a second over the cluster, about 5.5 months at 100 writes a second with three copies.
- *2. `migrate/retag.cpp` leaves two tags under one nonce and ciphertext.* A holder of disk images from before and after the migration can solve for GCM's authentication key H, the same for all data under the domain key, and forge tags. No plaintext leaks; a forged object still fails its hash. To read: whether a forged history frame or checkpoint is caught.
- *The coordinator's order (28 December):*
  - *a. A new envelope, inside 0.9.0, after the injected crypto, a change of its own.* New nodes read both forms. The new form is written only once every member runs 0.9.0 and the operator has closed the way back by an explicit, recorded step, refused while any member is older. Weigh AES-256-GCM-SIV, or a key derived from a 24-byte nonce (as XAES does), against salt plus HKDF. Measure the cost per object; the choice goes to the coordinator with figures, before code.
  - *b. The injected crypto* comes first, as its own change (step 6).
  - *c. Migrated data is sealed again* in 0.9.0, by a background pass after the way back is closed, with a status count of what remains. The upgrade guide gets the rule on images from before the migration.
  - *d. Rotation of the domain key:* a design, not code, and whether 0.9.0 needs it once a is in.
- *Read since:* `own_files` seals under the node-local key. *Settled by reading (28 December):* every read of a state from a history frame computes the record's hash again; the detail went to the coordinator by message.

**Pushes of `feature/upgrade-check` are held (28 December)** until the coordinator or the maintainer answers a question already with them; commits stay local. Findings not yet mended are kept out of pushed files from now on.

**The late claimer's message: written with its wire tests, on `feature/space-references`, compiled.** `dagda/repeat_claims` (control lane; CONTROL bytes allowed), `dagda/repeat_object` (data lane; one DATA object's bytes with its claims) and `dagda/repeat_reply`, in `store/messages.{h,cpp}` (`RepeatRequest`, `RepeatedClaim`, `Repeated`); tests `StoreMessages.ARepeat*` 4 and `EachTypeIsItsNamesNumber` (34 types); two fuzz cases. A node from before 0.9.0 refuses both by name. Nothing sends or serves them yet. The red tests of the member's judgement are written too, not compiled: ten `NodeDeclaredSpaces` cases on `struct Judged` (the claim that names no space; not proved; no head lists its author; above the heads; past them with no listing, answered `unchecked`; the proofs that must not count: a node's id called a space's own, a file altered, another node's, or in a directory put back, and a proof contradicted later). **Still to write, with the code's declarations:** an author two spaces list (no node makes one, so at the reachability's own level), the status count of claims kept because their space could not be told, and a delete's record past the grace counted apart with its age. Next: the handler, which judges and writes under the object's claim stripe, and the senders.

**Found by reading: a walk could stall under steady commits (28 December).** The handler answered `unchecked` for a claim its heads cover and its listing does not yet, even where the member already holds the object and that very claim. A walk's step is owed again on any `unchecked`, and ids are walked in id order, so fresh claims fall in every step and the cursor might never move. Mend: a claim already made there, on a copy held there, is answered `stands` without a judgement (nothing is written, and a removal still releases it). Test `NodeDeclaredSpaces.AClaimMadeThereAlreadyStandsBeforeAnyListingCoversIt` (id 134), to be seen red with the mend out. Being written with the senders in `store/distributed_store.cpp`: `claim_step` sends one `repeat_claims` for a step (`repeat_on`), no presence asked first; `absent` counts as nothing to claim. Then `claim_on_members` with the claim's space and this node judged too, and the placed copies. To tell the coordinator with the code. *Written, not compiled:* the handler's mend with its test (`8d07d56f`) and `claim_step` (`47eef2db`). *Settled for the next piece:* the body of `StorageServer::handle_repeat` (judge, renew, put, claim, batch by batch) moves to one function in `store/repeated_claim.{h,cpp}`, `repeat_here`, as `remove_here` is for a delete, so this node's own share of `claim_on_members` is judged by the same code a member's is; admission stays with each caller, and `DistributedStore::Stores` gains the reader of a space's heads. `claim_on_members` then no longer calls `retain_data` or `retain_control`: it repeats to each member and to itself, and places bytes only where the answer was `absent`.

**A fresh commit's claims are made at once (28 December, settled by reading; written and compiled; to be told to the coordinator with the code, since it changes the accepted judgement).** A member gets a commit's head before the repeat of its claims, so just after any commit its heads cover the number and its listing does not. Answered `unchecked`, nearly every repeat would be owed until the member's next listing, every commit would leave every member to be walked, and a commit's missing copies would wait too. The judgement where the heads cover the number is now:
- *The space is in this run's listing, which does not come to the number: write, bytes too.* Heads are kept over a start, so no listing there has ever come to the number, and none has ended the claim. A delete's record is asked first, as before. If the claim is over, the listing that comes to its number ends it: `release_unreferenced` walks every claim whose object the listing does not name, on every pass, not only what changed. The sweep takes the object's stripe and follows the listing's publication, so a judge under the stripe sees that listing.
- *The space is in no listing since the node started: `held`.* A sweep before the start may have taken the copy, so the claim is made on a copy that is there, and no copy is brought (`unchecked`).
- *Known edge:* a head set aside after a listing read it makes a later listing cover less. A copy may then come back until a listing covers the number again: room only.
- This takes the place of the handler's `standing` test (`8d07d56f`), and the walk no longer stalls, for the same reason.
- Assertions replaced, by name: `StoreRepeatedClaim.IsUncheckedWhileTheLastListingIsBehindTheHeads` is now two, `IsMadeOnlyOnACopyHeldWhileItsSpaceIsNotListed` and `IsMadeWhileTheLastListingIsBehindTheHeads`; in `NodeDeclaredSpaces.AClaimMadeThereAlreadyStandsBeforeAnyListingCoversIt` the next commit's claim is `stands`, not `unchecked`; the case of id 125 is now `AClaimTheMemberHasNotListedPastBringsNoCopy`, on a member started again. New: `AClaimTheMembersListingIsBehindIsMadeWithItsCopy` (135) and `AClaimTheMemberHasNotListedPastIsMadeOnACopyThere` (134). Breaks to see red: each of the two answers given as `unchecked`; `held` allowed to bring bytes.
- The body of the handler is now `store::RepeatHere` over a `RepeatReplica`, in `store/repeated_claim.{h,cpp}` (`e00ff543`); the server keeps the scope check, the admission and the events. `claim_on_members` uses it for this node, with the space carried from `heads/spaces.cpp`.

**The senders: written (28 December, `78b4b610`, `2f0fe127`, `e3b9ed05`, local; compiled).** `DistributedStore::claim_on_members` sends each member the commit's claims by `repeat_claims`, one task for each member, and each member judges them. CONTROL a member says it lacks is sent with its claims beside it. DATA is placed again only on a member that answered `absent` (or on this node, by `RepeatHere`), and only while too few hold it. `over` and `stands` end a member's debt; `unchecked`, silence or a failed placing keep it. `ClaimBarrier::retain_on_peers` now names the space, and the store reads a space's heads through `Stores::space_heads`. In the tests, `brings()` knows the new messages. Next, in order:
1. *Done (`2f0fe127`):* the tests that name the old claim messages cover the new ones (`OwedPastASilentPeer`, `OwedPastASilentClaim`, the two commit cases of `heads_exchange_test.cpp`; `SilentPeer::carried` counts the calls that carried given bytes). `store_distributed_store_test.cpp` :534, :578 and `store_scope_test.cpp:197` call `retain_data`, which still sends the old message, and stay. **An owed CONTROL claim is paid by the claim itself** (`pay_control_claim`): offered first and claimed after, an object a delete had removed there came back. Assertion replaced: in `AControlClaimReachesTheOtherAndTheSilentOneIsSentNothing` the claim is now the question, so the silent member is sent `repeat_claims`, and no call to it carries the object's bytes.
2. **The placed copies: written (`e3b9ed05`).** A copy this node sends of its own accord (repair's DATA and CONTROL pushes, an owed copy, a prompt copy) carries every claim it has on the object, by `repeat_object` or `repeat_claims` (`copy_message`), and the member judges each before it takes the copy. `Copied` says `held`, `over` (every claim ended there: the member is owed no copy, the debt closes, nothing is retried) or `not_taken`. The lane then makes only the claims not made with the copy, read again, since a commit may have named the object meanwhile. At most 1024 claims go with a copy; the lane makes the rest. **Left as plain puts, on purpose:** a caller's own write (`write`'s fan-out, `replicate_all`, a deferred put, a debt under a `PutClaim`), since an old claim that is over must not fail a new write; and the commit's own placing of an object found short, since its new claim is not among the claims here yet.
3. Compiled, and the named cases run once (23:07Z, above). The three repair tests that watch CONTROL copies know both messages since `896c9bd2`.
4. Four cases for the placed copies, compiled, none green yet but the second prompt copy (139): `NodeDeclaredSpaces.AnOwedCopyWhoseClaimsAreOverThereClosesItsDebtAndBringsNothing` (136; break: `over` answered as not taken in `pay_copy`) and `.TheClaimsMadeWithAPlacedCopyAreNotSentAgain` (137; break: `claim_placed_on` ignores `made`). `.APromptCopyWhoseClaimsAreOverThereIsNotTriedAgain` (138, 139; break: the prompt loop retries whatever is not `held`) and `.AControlCopyWhoseClaimsAreOverThereIsNotCountedRefused` (140; break: `push_control_to` refuses whatever is not `held`).
5. The coverage's three cases, green, their breaks still to run: `LedgerHorizonBuilder.TheReleaseCarriesWhatTheListingCoversOfEachSpace` (break: the builder drops `spaces`), `NodeDeclaredSpaces.AListingCoversEachAuthorAtTheHighestAnyHeadLists` (break: the lowest taken) and `.AnAuthorTwoSpacesListIsGivenAsItsOwnByEach` (break: `own` held to the space's own replica).
6. The delete record's figures in a node's status, written in `4081fc3b`, green, its break still to run: `NodeDeclaredSpaces.TheDeletesAMemberKeepsOnRecordShowInItsStatusUntilAListingCoversThem` (id 141; break: the collector ends or counts none).
7. *An edge to tell the coordinator with the code:* a caller's durable put with no claim, of an object whose older claims are over on a member that was away. Its ticket brings the copy plainly; after the writer starts again only the owed record is left, the copy goes with the old claims, is called over, and the debt ends without it. The next commit that names the object repeats its own claim and brings it. It belongs with the text that says a put with no claim is not protected until a commit names it.

**The delete's record is wired (28 December, `35ac34c7`, local, not compiled).** `remove_here` records every object a delete names, held here or not, before it releases a claim; the judge asks the records first; the collector ends what a listing covers. Settled in the writing: (i) the records and the wall clock travel as one small struct, `store::DeleteNotes`; (ii) the judge takes the ledger as a pointer beside the records, so a node with no ledger still asks its records and the rule lives in one place; (iii) a failure to look through the records is logged at WARN and the pass goes on, since a record kept too long costs room only; 1024 records a pass. Status: `dagda.store.delete_records`, `.delete_records_past_grace`, `.delete_records_oldest_ms`; the guide does not name them yet.

**The late claimer's code: the shape, settled by reading (28 December), to be written next on `feature/space-references` (local, not pushed).** Order: coverage in the listing (written with its tests, `ee991849`); the judge (`2b5b6145`, nine unit cases `StoreRepeatedClaim.*`) and the member's handler (written after it: `StorageServer::handle_repeat`, `heads::space_heads`, `Node::space_heads`), **none of it compiled**; next the delete's record; then the senders.
- *The listing says what each space covers.* `RegisterReachability::release` (register_reachability.cpp:587-658) adds, beside its one lowest clock, for each space it listed: each author's number, the highest any of that space's usable heads gives. The highest and not the lowest: a commit one head is past is in that head's own history, and the listing names what every head names, so what none names no merge of them can bring back. It lists too the authors proved the space's own (`spaces_own`, less `_known_nodes` and `elsewhere`), for a claim that names no space. A space with a value that cannot say its references, or not declared, is marked as unable to say.
- *In the owner's union:* the spaces' coverage goes through, but an author the owner's own clock lists is dropped from every space's own authors, so a claim of that author that names no space is written.
- *The judgement, in this order, for one claim on one object, under its claim stripe:* the space is the one named, or the one space whose listing gives the author as its own; none found, write. A delete's record covers the number: over. No usable head of the space covers the number (read now, not from the listing): write. The space cannot say: write, as today. The last complete listing does not cover the number: write, or `held` where the space is in none since the start (changed; see "A fresh commit's claims" above). It names the object, or the published inventory does: write. Else over.
- *How it is judged without reading heads under a stripe (settled 28 December, 20:10Z):* the listing L0 is taken and the space found; the usable heads' highest numbers are read, clocks alone; then, under the stripe, the listing L1 and the published inventory. Heads that cover the number: go on with L1. Heads that do not: write when L1 is L0 or does not cover it either; unchecked when L1 is newer and covers it, since the commit and a sweep may both have come between, and the next ask settles it. Reason: a head read may wait on the device, and a claim stripe holds up every put and delete of its objects.
- *What cannot be read:* a space not open here, or one no listing ever covers (neither a register space nor declared): write, or its debt would never end. No listing published yet: unchecked for a claim that names its space, write for one that names none. A read that fails, or a node not yet open or stopping: unchecked.
- *Settled in the writing:* the listing L0 is taken once for a whole message, before any head, since its claims share what was read; bytes go in before their claim, both under the one stripe; a copy that cannot be renewed because the device failed is `unchecked`, not `absent`; a sender's time that runs out part way ends the message 408 `too_late`, and what was made stands. The time counts from the handler's start; from the socket comes with the deadline mend.
- *Its parts:* the judgement is a pure function in `store/repeated_claim.{h,cpp}` over the two handles and the heads' numbers, tested alone; the heads are read by a free function in `heads/register_reachability`, which the node hands the store server guarded as `Node::Currency` is. Lock order as `remove_here`: stripe, currency, spaces; the head read takes no stripe.
- *The delete's record: its shape (28 December, 20:22Z, from reading; not written).* A concrete class of its own in `ledger/`, over one `ObjectTrie` in a new directory under `retention/`, sealed under the node-local key. The value is the time (Unix ms) and the delete's clock, an author and a number each. Why a trie: it journals and syncs each change before it answers, and its memory is a bounded cache, so nothing grows in memory with the records. Why its own directory: a build from before 0.9.0 ignores what it does not know there, and `ObjectState` stays as released. A second delete of the same object keeps the highest number for each author. `remove_here` writes it under the claim stripes, before the release and the unlink, for every object the delete names, held or not. The judge asks it right after the space is found, whether or not a head covers the number. The collector drops, a bounded number a pass, those a complete listing's coverage reaches; it counts those past the grace, with the oldest's age. To check in the writing: what `migrate/manifest.cpp` and `migrate/migrate.cpp` say of a directory they do not know, and that an old state opens with none.
- *Three changes to that shape, found by reading `remove_here` (28 December, 20:30Z; to be told to the coordinator with the code).*
  1. *An author the listing already covers is left out of the record as it is written.* The delete's clock names every author the caller has seen, and it would be stored once for each object. The entry is needed only while no complete listing covers its number: left out when a space that can say its references covers it in the last listing and that listing does not name the object. The same test ends an entry later, so there is one predicate for both. A delete on a member that is up to date then writes no record and costs no sync.
  2. *The judge asks the record first, before the space is looked for.* Had the claim come before the delete, the delete's own clock would have released it, whatever its space. So a claim whose space cannot be told, or whose heads cannot be read, is still answered `over` when a record covers it.
  3. *A clock is kept once, not once for each object.* The message allows `max_remove_clock` authors (store/messages.h) and `max_remove_batch` objects; one trie value holds about 680 authors, and a member that never opened the space, or has no listing yet after a start, can leave none out. So one trie holds the objects' records (first delete's time, a clock's number) and the clocks (a head with how many objects name it and each page's first author; pages of 512 authors). A clock's key is sixteen zero bytes, its number and the page: no object's hash begins so. A second delete of an object merges the two clocks into one, the higher number of each author; past 131072 authors it is refused by name before anything is deleted. A clock goes with the last object that names it.
     An author is left out only where the listing gives it as one space's own and no other space lists it: stricter than the first form of this rule, since a claim under a shared author may be another space's.
     **Written:** `ledger/delete_records.{h,cpp}` with `LedgerDeleteRecords` (13 cases), the wiring (`35ac34c7`, above), and the migration (`8d868ff0`): `retention/ledger-deleted` is one of the known ledgers, re-sealed both ways; the manifest compares its records byte for byte where the state has one (`SectionKind::deleted`); `docs/migration.md` says so. Cases `MigrateState.TheRecordOfDeletesMigratesWithTheRestAndGoesBack`, `MigrateCompare.TheRecordOfDeletesIsCompared`, `MigrateCompareDamage.ADeleteRecordLostOrChanged`; each still to be seen red under a break.
- *Where it goes:* a port the store server is given (the root wires the node's), so that `storage_server.cpp` knows no space. Bytes and claim are written under the one stripe if any of the object's claims says write; bytes missing and not held: absent.
- *Senders:* `claim_on_members`, `claim_step`, `claim_placed_on`, `push_control_to`, `offer_control_on` in distributed_store.cpp; the space is carried from heads/spaces.cpp `retain_on_peers` and `owe_peers`, which drop it today (`retention_dot`). `over` and `stands` end that member's debt; `absent` places the bytes; `unchecked`, or no answer, keeps it.

The suite's script on build-host-3: `/srv/dagda-mends/suite6.sh` (once, one core, as `nobody`; it refuses unless the tree is `d68ae862` by checksum and nothing is left to build; `suite6.exit`, `suite6-run.log`). The last one took about 53 minutes on one core.

**One owed lane for each peer: the design (28 December; written in `a8a67858`, not compiled).** The four red cases are carried onto today's code (`286b0b0e`, committed on `feature/space-references`, not compiled or pushed): `OwedPastASilentPeer.*` 3, `OwedPastASilentCheck.*` 1, with `fixtures/silent_peer.h`. To be seen red before the mend. All of it in `distributed_store.cpp`: `settle_owed`, `owed_loop`, `settle_control_owed`, `walk_claims`.
- The owed thread starts a pass and never waits on a peer. A pass gives each present peer (this node too, for DATA) one lane, a thread; a peer whose lane from an earlier pass still runs gets no second one and counts as not heard in this pass. So a peer stuck in a long put holds back neither the others nor debts made meanwhile.
- A lane does what is owed to its peer in this order: CONTROL offers and claims, then DATA, then that member's claims walk. CONTROL first, as in repair: it names the DATA.
- Silence sends nothing and ends the lane until the next retry (`owed_retry`), never at once, or a silent peer would be asked without a pause. A lane that ends with an answer, and was wanted by a pass meanwhile, makes a pass due.
- A debt is settled by the last lane to finish with it, under today's rules (every member heard, forgotten only on a yes from each). A closed number is recorded as owed plainly before the claimed debt goes, then a pass is made due.
- A CONTROL claim sought on fewer than every node is made on every peer present, and settled at the count sought: the claims walk brings it to every member anyway, so more is no harm.
- The bodies held at once are bounded over all lanes (four). `recover_lost_control` stays on the owed thread. A stop ends the calls and joins the lanes.
- **As it is to be written (28 December, after reading the code; where it differs from the points above, this stands):**
  - *Settled by votes, not by the last lane.* A pass holds the debts it read and, for each, the members that said yes. Each yes checks the debt against the membership as it is then, not as the pass found it: DATA is paid when every member of today's set said yes and (all members were heard, or the set is as large as the configured copies); a CONTROL offer when every node known did; a CONTROL claim at the count sought. A lane skips what is settled already. One mutex guards the votes and is held over no call.
  - *A debt recorded again during a pass.* `OwedCopies::mark()` is read before the debts, and `paid(..., since)` and `paid_control(..., since)` refuse a debt recorded after it, one already held and recorded again included. Under the record's own lock, in memory only. This replaces the `renewed` set. Red tests at the record.
  - *Silence ends the section, not the whole lane* (CONTROL, DATA, the walk), so one object a peer never answers for cannot keep the classes after it waiting for ever; the next pass goes on after that object, a cursor for each peer. A refusal is an answer, and the lane goes on.
  - *A peer that was silent is asked again only by a timed pass, or on its own return.* Another peer's return does not ask it. Timed passes keep their own time, so passes made due between them do not put them off.
  - *CONTROL goes in slices of 128 ids*, each settled by itself: a peer that falls silent part way keeps what it was given, and a lane holds one slice's bytes, not the whole graph's.
  - *An owed offer to a peer that does not say what it holds sends nothing.* `offer_control_on` gets a `silent` out-parameter as `retain_on` has; the caller's own offer keeps today's rule.
  - *Numbers released here* are turned into plain debts before the pass reads the debts.
  - A lane's thread is `threads().once("dagda.owed-lane", ...)`, started only when there is something for that peer. The destructor joins the owed thread, then the lanes.
  - *A lane given a newer pass goes on to it itself*, in place of making a pass due, so lanes cannot wake one another in turn. *A claimed DATA debt whose number is closed at one member* is owed plainly at once, and the other members are still asked under the claim, since each has its own answer for a ticket. *Passes made due by an event rest ten times as long as the last took to read*; a timed pass does not wait for that.

In hand on `feature/space-references`, pushed:
- *The start-up memory tests* (`792165ce`): `StoreMemoryWait.ANodeWhoseMemoryCannotHoldAnExtentOfAClassOpensAndSaysSo` and `.ANodeWithRoomForEveryClassSaysNoneIsShort`; red until the code. A background class's room is the capacity less the control, foreground and loader reserves; the reassembly reserve is not taken off (Dannan retained_memory.cpp:161-164).
- *Work done after its sender gave up* (`8682757f`): `StoreLateWork.AClaimIsNotMadeOnceItsSenderHasGivenUp` and `.AClaimedPutIsNotStoredOnceItsSenderHasGivenUp`. They build the messages by hand, so they must carry the time left once the messages do. *Found by reading (28 December):* a handler cannot count from the frame's arrival, as decided: Dannan's scheduler stamps when a request was queued but gives the handler no time, and its queues are bounded by jobs and bytes, not by time. `handle_repeat` therefore counts from the handler's start, and the wait in the queue is a known gap. Dannan asked for the arrival time (no wire change); the end is not strict until it lands and the pin moves.
  *What an end cannot promise (28 December, with Dannan):* Dannan would stamp a message's first fragment (it has put this to the coordinator; not promised). Before the stamp there are waits with no bound in time: the sender's queue, the way, and the kernel's buffer while a full memory ledger has the reader paused. Until the stamp comes, the wait in `Session::admit` and the scheduler's queue are uncounted too. So "after the second round plus the longest deadline nothing old can land" is NOT true, and no safety may rest on it: the end makes late work rare, and the check at the write is what makes it harmless. By reading, each late message as the code has it:
  - *a claim* (`retain_objects`) is refused where the object is not there (storage_server.cpp:542-568); where it is, it holds a copy too long: room;
  - *a claimed put* whose number is closed is refused; otherwise it leaves a claimed copy: room;
  - *a repeated claim* is judged by the delete's record and the heads as they are at the write; with the record gone it may write a copy back: room;
  - *a delete* releases only claims its own clock covers, and keeps what is still claimed or named (remove.cpp:74-111). It can take a copy put again since under no claim, the window documented for the unclaimed put; the commit's own claim then finds it absent and pays or refuses by name.
  None loses what a commit was told it had. The freeing round, not written yet, must keep to the same: a commit counts only a claim that was answered, a node with a claim still owed or a commit under way answers "needed", and a claim that lands after the free finds the object absent. Red tests to add, each with its message delivered after every bound has passed: the claim after the free, the delete after a claimed put, the repeat after the record's end.
  *The shape (28 December, from the reading; not written, waits until the late claimer's tree has compiled):*
  - One field, the same everywhere: the mark `0xfd` and the milliseconds left as a u32, last in the payload. `repeat_claims` and `repeat_object` have theirs already.
  - Carried by all that makes or ends a claim: `retain_objects`, `remove_objects`, and the three puts, `have_control_objects` and `object_durability_barrier` when they carry a put's claim. One of these without its end is refused by name when decoded (400), so none can be sent without it unseen. A plain put or question has none: what it leaves late is an unclaimed copy, room only.
  - The sender fixes it from the call's own deadline when it encodes; the wait in its own send queue is covered by the sender's rule (maybe done until its deadline and that queue's bound have passed).
  - The member looks twice: after the wait for admission, and again under the object's claim lock just before the claim is made or ended. Past the end it answers 408 `too_late` and has done nothing for the objects not yet reached; a batch already part done says so by the same answer, and the sender keeps the whole debt.
  - Tests: the two red ones, their hand-built messages given the end; a late `remove_objects` that must leave a copy put again since (the loss case of 0.8.6); a late offer and a late barrier with a claim; each message without its end refused; the pinned bytes of `StoreMessages` replaced for the changed forms, named to the coordinator as replaced assertions (no mixed roll, so no old form is read).
- *The freeing rule's hole* (`f3f3df6b`): `StoreUnkept.AClaimThatPassesToAMemberAlreadyAskedKeepsTheObject` (needs the second round) and `.AClaimThatPassesAtEveryQuestionKeepsTheObject` (needs the watches). By reading, the hole is in today's code for CONTROL: `UnkeptSurvey::unkept` (unkept.cpp:68) asks each peer once, one after another.
- *The two late paths' red tests* (`3bf6825e`): `NodeDeclaredSpaces.TheWalkOfAMemberBehindMakesNoClaimItsHeadsArePast` and `.ACopyRepairPlacesIsNotClaimedWhereTheHeadsArePastItsClaim`. The second counts messages by `brings()`, which must follow the push when bytes and claim travel in one new message.
- *The mend for a commit over a missing object: committed and pushed* (`7394bf45`, under it). `ClaimBarrier::retain_control_here` answers `ControlClaimed` (recorded, and what no node present gave); a CONTROL object in `Introduced::brought` and not carried is refused as DATA is; both refusals name the first eight objects and count the rest. To turn green: `NodeDeclaredSpaces.ACommitOverAMissing{Data,Control}ObjectIsRefusedAndSaysWhich`. To stay green: `...ACommitThatStillNames{Data,Control}WhoseHolderIsAwayIsMade`, seen red once with the carried objects checked too. New: `HeadsCommit.AControlObjectNobodyPresentGivesRefusesTheCommitAndSaysWhich`. `HeadsCommit.AnObjectNobodyPresentHolds...` now asserts the id as well (stricter). A merge is not refused: it brings nothing of its own.
  - *Seen on the way, not settled:* a node-local space claims no CONTROL object a value names (`NodeLocalClaimBarrier`), so nothing would keep one; it refuses DATA. Read whether any codec can name one there.
- A case about CONTROL going must step the passes' own clock (`options.maintenance.time`) as well as the wall.
- *Cases 100 to 102 are mended* (`aa6f945a`; `COMPLETED.md`): 3 ran, 100 and 101 red by their own assertions, 102 green. The merge case under `mergehold` counts: line 592 proves the object this node's to sweep before the merge, and it held; line 631 fails because the sweep took the object and its record with it.
- **Finding: claims reach a member by two paths outside the late claimer's rule:** `claim_placed_on` (a copy placed earlier is claimed later in its peer's lane, under the claims standing then) and the walk (`walk_claims`, :2852). Their red tests are written (`3bf6825e`); the mend is the same check at the write (agreed).
- **A stored copy and a delete that comes late or out of order** (agreed, in place of a clock on each copy): a put for a space carries its claim (`PutClaim`), which no delete's clock ends, so it is safe by reading; a put with no claim is not, until a commit names the object. Red tests: late and reordered, each on a claimed put (seen red with the put's claim broken) and on an unclaimed one. Mend: a put answered "stored" for a space always carries a claim, and the unclaimed put says in its own API words what may happen to it. **Condition, met by reading:** every caller is listed under Decisions; the split is agreed with the coordinator (28 December), so the tests and the mend may be written.
- **The four put and delete cases are written and proved** (`9c1e9816`; `COMPLETED.md`): the two under a hold green, and red with the put's claim broken; the two with no hold red by design until the time-left rule and the unclaimed put's words.
- **The Dannan pin stays on `f84d4f5f` until Dannan lands wire version 5 and the mend of its own owed pass** (the coordinator, 28 December; the id to come), and then moves straight there. Dannan's owed pass is refused by its own route table, so with two nodes a missed write can stay on one disk; `f84d4f5f` is older than that step and does not have the fault. **Never to `6d06b61b`:** it counts an even set by the new rule but still speaks wire 4, so it cannot be told from an older node. With wire 5 the two refuse each other by name. Read what changed in its API first; every node of a run is built on one pin.
- *With a later pin (Dannan's memory ledger change for 0.16.0, written there and not landed; Dannan told, 28 December):* `ClassWaits::Outcome::gave_up` is split into `stopped`, `cancelled` and `deadline`. Ours to change with that pin: `store/ordered_waits.h:78` returns it and `store/data_work.cpp:257` compares it. Nothing else of ours is touched, by reading: no shed callback, no `Budget` of our own.
- **Decided (the coordinator, 28 December): what the reordered case with no hold asserts in the end.** The time-left rule turns the late case with no hold green; the reordered one stays red, since its window is documented and not closed. So, with the mend: after the delete, a commit that names the object is refused by name, or the copy is paid back to the full count; never accepted silently short. Recorded as a replaced assertion, citing the sentence of the API's documentation it tests, and counted only once seen red under a break that lets the commit stand short. The present assertion stays until the mend lands with it.
- *Owed with the late claimer:* its remaining red tests that need no declaration; two wait for the new message's declaration (a check that cannot run, an old frame), and one for the operator's figure (a record past the grace, with its age).
- *Owed still:* the breaks for the late repeat's guards, which need its mend.
- *Macha's live check (28 December, relayed):* one head, 17,930 CONTROL objects, each held on all four live nodes, hashes good. DATA and older generations not walked. The nodes run Dagda 0.5.0. **0.5.0 (`e08dc8b4`) has the CONTROL fault too, by reading:** distributed_store.cpp:2985-2986 drops what it cannot make local and answers true when nothing is left; the commit's barrier sees only that (space.cpp:521-525), and a direct caller gets `held_here` alone (:3032), with no list. A commit's DATA is refused.
- *Decided (the coordinator, 28 December): the operator's check opens no store,* because opening one writes (draft 3, "Heads that name what nobody holds"). Its red test is specified there and is written first, with the call's declaration, when the hold lifts. Guard written now, not compiled: `MigrateComparePass.APassLeavesATemporaryAndATornPackTailInEveryStore`; to be seen red with the pass opening a `LocalStore`.
- *Tools that open a store, by reading:* `macha-metadata-dump --objects` does, with no lock, in the default mode: unsafe on a running node, by path. `dagda-restamp` opens one under both locks, so it refuses a running node. `dagda-migrate` takes the locks; its manifest pass opens no `LocalStore`.
- *Macha's answer (28 December, relayed):* no `--objects` run on a running node found since 22 November; 17 to 22 November cannot be ruled out. *The migration at the cutover, by reading:* it was `dagda-migrate` 0.3.2 (dry run on 19 November: 0.3.0). Both take an exclusive, non-waiting lock on `.macha.lock` in the state, then each backend, CONTROL and the cache, before the first write; the manifest pass takes shared ones. Macha 0.94.2 held the same file, exclusively, in its state path for its whole run, so a running node on that state was refused. One path returns before the locks: a state already v19, with no metadata to move, where the only change is removing a finished run's progress record.
- *Waiting on others:* the maintainer (the number 0.9.0 when the code is ready); the coordinator (the missing folder's names and since-when limit, the copy count's design, the hosts' answers on "kept by claim"); Dannan (its 0.16.0 mends, hosted CI, (g5), the 4.7 model). Macha checks its own live nodes, read only.
- *Every run script runs the tests as `nobody`,* so that the three cases needing real permissions are not skipped.

**0.9.0 goes ahead (28 December, 00:06Z; the maintainer through the coordinator: "Finish their releases").** Its scope is as planned: the collection rule's rethink, the CONTROL refill, the missing DATA folder, the copy count as a tool; without the forge's upgrade steps. The hold on new work is lifted. The live forge is deleted from all nodes; everything done only for it is void. Pushes go to GitHub only, fast-forward only; the rewrite of a host's name in pushed history is done. **Late, before the 0.9.0 gate can pass:** the joint upgrade run with Dannan (Decisions, 28 December), once founding over old stores is built. The six branches held off GitHub are in `build/held-six-2026-12-27.bundle` (sha256 `bfab4311...`), pushed nowhere. **Ilmarinen plans its completion against 0.9.0 and 0.10.0** and was answered from this plan (28 December); its draft section on Dagda comes here for a check before it goes to the maintainer.

**Decided (the coordinator, 28 December): two durability holes not yet on `feature/space-references`, both in 0.9.0.** (1) Repair of what nothing names (slice one written, above). With it, by reading `settle_owed` and the write path (distributed_store.cpp:2536, 1647): a set short only because the cluster is small is paid once every known member is heard, so a node that joins later is owed nothing, and an object nothing names stays short for good; no test yet. (2) One lane for each peer in the owed pass (`feature/owed-lanes`, tests not run). (1) goes with the CONTROL refill, the small-cluster case included, red tests first; (2) straight after. Asked of Ilmarinen: a red case that writes on one node alone, joins two empty nodes, stops the writer and reads everything.

- *The late claimer can bring back a removed object, here and on every other member (the coordinator's order, 28 December; by reading, not forced yet).* The rule to hold: **the repeat never writes an object whose removal or sweep is ordered after the claim it repeats, on any node.** Checked at the point of writing, not before.
  - *Here:* `retain_control`'s own step reads each object and puts it back (distributed_store.cpp:4726-4729), under no claim stripe. `renew_control_here` (:1167) already does what its comment wants, making the object young under the stripe and writing nothing.
  - *On a member:* `offer_control_on` (:4446) asks what the member holds and sends what it lacks. `put_control_object`'s handler (storage_server.cpp:439-445) writes with no condition, under no stripe and without asking whether a delete has marked the object. So an object the member released and removed since the commit is written again, then claimed again under the old number. `retain_objects` (:530-555) is sound by itself: it renews under the stripe and refuses what is absent or marked.
  - *How a member tells "removed after this claim" from "never had it" (DECIDED, A, the coordinator, 28 December, with the five conditions below).* Not from its ledger as it stands: a record holds the highest remove seen, but `prune_unclaimed` (retention.cpp:1126) forgets it once the object is gone, in the same collection step (collector.cpp:241, :328).
    - **(A, chosen) The member's own heads say it.** A commit's claim is only released by a head whose clock covers its number. So at the write, under the object's claim stripe: number not covered by the member's heads, write it; covered and a head names the object, write it; covered and no head names it, the claim is over, so write nothing and answer "over", which the sender counts as paid. No new stored state. One gap to close with it: an explicit delete can remove an object before the head that drops it arrives, so `prune_unclaimed` keeps a removal's record until the heads' clock covers it.
    - (B) Keep every removal record for a fixed time. Refused by me: a member away for longer still gets it wrong, and the records grow.
    - (C) The sender checks its own heads before it repeats. Refused by me: it is not checked at the point of writing.
    - *Wire, for A:* the bytes and the claim go in one new message type, which the member writes and claims under one stripe. A new name, so an old frame is a type nobody registered and is refused, never misread.
    - *The coordinator's conditions:* (1) "no head names it" means no head of any space on that member; "covered" is judged by the clock of the space whose claim is repeated, and how that space is known is settled in writing here before code. (2) With several heads standing in a space, any one naming the object means write it. (3) "Over" is paid only for that member and that claim number, and the sender records the reason; a member whose check could not run (a lock not taken, heads not loaded) answers an error, never "over". (4) The removal records kept until the heads cover them are counted, and the count is a figure the operator can read, as `dagda.store.control_missing` is: a member whose heads stall keeps them. (5) Red tests: each of the three branches, the explicit delete that arrives before its head, an object two spaces share, an old frame refused.
    - *To check before code:* condition 1's space, and what "does a head name this" costs. If it is not cheap, the figure goes to the coordinator before any index is chosen.
  - **The two checks, settled by reading (28 December, about 01:45Z; no code yet).**
    - *The space.* `Exchange` knows it; `StoreClaimBarrier` drops it (`retention_dot`, spaces.cpp:26). `retain_on_peers`, `owe_peers` and the new message carry the space with the author and number. "Covered" is the greatest number any of THAT space's heads gives the author, from the heads' own clocks. The release's own clock will not do: it is the lowest over all spaces, and zero with several heads (register_reachability.cpp:592, :621). So the release's listing also carries each space's own clock.
    - *The cost of "does a head name this".* Asked of the heads it is a walk of every node of every space's trees, since nothing leads from an object's id to the key that names it: not affordable for each write, and no figure was measured. **It is not needed.** A commit's claim ends in two ways only: a release pass, against the listing it has just published (`ReleaseHorizon`, collector.cpp:195-231, kept in memory with a lookup by id), and a caller's delete, DATA only (`release_observed`, remove.cpp:74). So under the object's stripe: (1) the ledger's record says a delete ended this claim: over; (2) no head of the space covers the number: write; (3) covered, and the last listing or the published inventory names the object: write; (4) covered, and a complete listing whose heads covered the number names it nowhere: over; (5) covered and no such listing (just started, or a head unreadable): an error, asked again later. One head clock and three lookups; no index.
    - *Where this differs from the agreed words:* the listing may be older than the standing head. An object let go and then named again by a later commit answers "over" for the OLD number only; the later commit has its own claim, repeated by itself.
    - **Agreed by the coordinator (28 December), all five points:** "over" ends only that number's debt. One more red test: after "over" for the old number, a later commit that names the object again is still owed and is paid by its own repeat.
    - *The delete that arrives before its head, made exact by reading (28 December, 03:23Z).* `remove_here` (remove.cpp:59) keeps what the member's published inventory names, and keeps all when that inventory is behind the member's own heads. So with a space the case is only this: the member has accepted neither the commit that named the object nor the one that dropped it, and the delete's clock covers the first. Then check (2), number not covered, would write it: check (1), the ledger's record, must come first and must still be there. **The test:** DATA object on both, `b` refuses heads from `a` (both ways: offers, and what it asks for), the repeat stopped at the gate; `remove_objects` sent to `b` alone with the commit's clock; asserted `removed` there and `b`'s head unchanged; a collection step at `b` (which prunes the record today); the gate opened; the object must not be back at `b`. Needs no new declaration. The other two cases (a check that cannot run, an old frame) need the new message's declaration.
    - **A hole in the agreed fix, found by reading (28 December):** in just that case the member often holds no claim yet, and a delete leaves no record for an object with none (`release_changes_locked`, retention.cpp:562, skips it). Check (1) would find nothing, check (2) would say "write", and the removed object would come back. So fix A also needs the delete itself to leave a record, with the caller's clock, for every object it removes, claim or none; kept until a listing covers it, and in condition 4's count. **Agreed by the coordinator (28 December), with the three conditions below.** The case is written, not compiled: `ALateRepeatOfAClaimDoesNotBringBackWhatADeleteRemovedBeforeItsHeadCame` (id 100). It is **not in the tree on build-host-4** (`a3942985`); it goes with the next build, wanted red.
    - **The end of a delete's record that no listing can cover (AGREED in shape by the coordinator, 28 December, with three changes; no code).** The record exists to stop one thing: a late repeat of a claim the delete's clock covers. So it may go once no member can make such a repeat. A listing that covers it is the cheap proof; past the grace without one, the members are asked.
      - *Why some member still can:* a delete goes only to the nodes present (distributed_store.cpp:4904), so one that was away keeps the claim and walks it to a member marked behind when it is back. And no delete drops the claims a node owes on objects it does not hold (`ClaimDebts`' elsewhere list; by reading, only the last mark cleared or `drop_covered` does).
      - *The question, in batches:* "do you hold, owe, or have on its way a claim on these objects that these clocks cover?" Asked of every known member, twice. At the first question the member starts a watch in memory on those objects and clocks; at the second it also says whether it took in any such claim since. The record goes only when every known member answered no both times, with its watch unbroken, or was retired. The second question starts after every first answer is in.
      - *Why two:* with one, a claim can pass from a member not asked yet to one that has answered. With two and an unbroken watch there is an instant, between the rounds, at which no member had it, and nobody can repeat what nobody has.
      - *What voids a round:* a yes, silence, a member restarted between (its watch is gone), a member that joined since the first question. It is asked again at a later pass. No time limit ends a record, and nothing else waits for it: writes, reads and deletes go on.
      - *A member away for long* keeps the record, counted with its age and the members waited for, as for stranded objects. Retiring it ends the wait.
      - *Where the record and its time live:* in the new ledger file of draft 3, not in `ObjectState`, so that an older build that opens the state reads no record it does not know.
      - **The coordinator's three changes (28 December).**
        1. *One mechanism.* One "does anyone still need this" round, with watches, for both questions: ending a delete's record, and freeing an object never claimed here. The two-round rule goes for the freeing too. *Checked by reading: the freeing rule as agreed (draft 3, "Between the answers and the free") has the hole.* Its condition 1 sees only what reaches the freeing node; a claim can pass from a member not asked yet to one that has answered, and every answer is then "not kept". What it costs: a claim is taken only where the object is present (`retain_objects`, storage_server.cpp:542-554), so the claimed copy stays there, and this node frees its own, one copy too few of a named object. A finding; its own red test.
        2. *"On its way" is bounded by deadlines, not measured.* Every message that carries a claim carries its end, and a receiver refuses one past it; the record goes after the second round plus the longest such bound. **A fault today, by reading:** the request carries no end (storage_server.h:56), and the server waits by its own bound, `data_wait` 120 s or `admission_wait` 30 s, so it can work off a message its sender has given up. Red test first, mend in 0.9.0. *Decided (the coordinator, 28 December):* the end travels as time left, because two nodes' clocks differ. The receiver counts it from when its reader takes the frame off the socket, and refuses the work once it has run out. Time in the kernel or the sender's queue cannot be measured, so the sender takes a call that timed out as maybe done, never as not done, until its deadline plus the bound of its own send queue has passed; the two-round watch counts from then. *0.7.0 and 0.8.6, by reading (28 December, sent to the coordinator; the delete with a clock read in 0.8.6 only):* no loss of committed data found. A late delete can remove a copy stored again since and not yet claimed (0.8.6 remove.cpp:59-113, storage_server.cpp:388): the commit is then a copy short, or refused if none is left. A late claim or put costs space only. Red test wanted: a delete times out, the object is put again and acknowledged, the delete lands, the copy stays. *Also decided:* claims that repair's copies carry to a member outside the late claimer's rule are a finding with its own red test, covered by the same check at the write.
        3. *The older build is a test, not a reading:* an older build started on a state that holds the new ledger file runs, ignores it and leaves it untouched. A case of the joint upgrade run.
      - *Order (the coordinator):* the merge and delete cases, the whole suite, then this.
      - *Red tests wanted:* a record for a space the member never opens ends after both rounds; a claim that passes between two members between the questions keeps it; a member away keeps it, and its return with the old claim brings nothing back; a restart between the questions voids the round; a retired member ends the wait.
    - **A claim that names no space (28 December, by reading; Dagda's, told to the coordinator).** The walk and a placed copy take their claims from the old ledger, which holds author and number only. The author says the space: since 0.5.0 each is made at random for one space (`Replica::OwnAuthors`, replica.h:206). So the new message carries the space where the sender knows it, and where it does not the member finds it:
      - *Exactly one space's heads list the author, and the member has proved the author a space's own* (`RegisterReachability`, `_proven` and not `_known_nodes`): judged by that space, by the same five steps.
      - *Listed by none:* not covered, so write. *Listed by several, or not proved, or known to be a node's id* (what spaces wrote under up to 0.5.0): which space it speaks for cannot be told, so write. That never loses data; it can keep a copy longer, exactly as today, since a release clocks such an author at zero (register_reachability.cpp:652-655). Not an error: an author that has left for good might never be proved, and the debt would never end.
      - *So the release listing carries, for each space, its clock for the authors proved its own,* and nothing for the rest.
      - *What "proved a space's own" rests on (accepted by the coordinator, 28 December, who asked for it in writing).* Nobody signs it. There are four sources, all read by `RegisterReachability`: (a) this node's own author file for the space (`Replica::own_authors`), sealed under the node-local key; (b) in a register space, a commit here with one author, whose newest registers name a writer other than that author (`prove`, :358-365), the commit checked against its hash; (c) in a declared space, a present member's answer about the authors it made itself, over Dannan's authenticated session, taken only for authors the heads here list (`ask_authors`, :285-290); (d) the proofs kept from before (`Replica::AuthorProofs`), one file sealed under the node-local key, dropped whole when it cannot be read or the directory is a copy put back. An id known to be a node's is never taken as proved, whatever the four say. **The trust model, for the guide: an authenticated member is trusted on its own authors.** The consequence of a lie in (c): a claim can be judged covered when it is not, so a member could get a copy freed early. Such a member can delete anyway; accepted as stated (the coordinator, 28 December).
      - *The seal:* AES-256-GCM under the node-local key (HKDF from the node's key custody), a fresh random 12-byte nonce, the associated data naming the domain, the space and the file's magic, so another space's file does not open. No RSA. **It does not go through the injected crypto port:** `sealed_file.cpp`, `ledger/sealed_journal.cpp` and `ledger/unreferenced_since.cpp` call Dannan's free functions `dannan::identity::aes_gcm_seal` and its open; only `domain/wrap.cpp` and `agree/durable_store.cpp` take a suite. Older than this work and the same for every sealed ledger; reported to the coordinator, who placed it: item 6 of "Resume here".
      - *A directory put back* is known by what a copy cannot carry: `own.meta` holds its own inode and birth time (`heads/own_files.h`), and no copying tool sets a birth time. *Not seen:* a whole file system or virtual machine put back, a file system with no birth time, or a backup older than `own.meta`. There an old proofs file is believed until what contradicts it is read again.
      - *What it costs is shown.* The status counts the claims kept because their space could not be told, objects and bytes, with the oldest's since-when. **Written in `55849fa4` with its tests, five breaks (`u-*`) and guide text; not compiled, not run. The shape:**
        - A class of its own, `ledger::UnplacedClaims` (ledger/unplaced_claims.{h,cpp}), built by the node over the claims, the DATA pool and the CONTROL store, handed to the collector as `CollectorServices::unplaced` beside `deletes`, and asked in `release_step` after `end_delete_records`: `look(listing, limit, now_unix_ms, grace)`, a bounded walk by `ClaimStore::next_retained` over DATA then CONTROL, `CollectorBudgets::unplaced_budget` objects a pass. No listing, no look.
        - Counted: an object with a copy here untouched for longer than the grace, which the listing does not name, holding a claim with no space whose number the listing's release clock does not cover and whose author is not the `own` of exactly one space. Within the grace nothing would be freed anyway, so a fresh commit's claims do not show.
        - Bytes from `payload_size`, since-when from `untouched_for`, both there already on the pool and the CONTROL store: no new file and nothing kept a claim. Figures publish when a whole walk ends.
        - Status names: `dagda.store.claims_unplaced`, `.claims_unplaced_bytes`, `.claims_unplaced_oldest_ms`; in the comment at node.cpp ~:1940, `docs/guide/registers.md` after the delete records (~:151), and the known limit in `docs/guide/background-work.md`.
        - Tests, `LedgerCollector` on `GcBed` (as `APassEndsTheDeleteRecordsItsListingCoversAndCountsTheRest`): counted for an author no space lists, one two spaces give as their own, and one listed but not proved; not counted for one space's own, an object the listing names, a copy within the grace, a claim on an object not here; a walk longer than the budget publishes only when whole.
      - *The stranded-object rule does not free these copies:* it is for objects never claimed here, and these hold a claim. One whose author is proved later goes by the ordinary release. One under a node's id, or whose author is never proved, stays until a delete names it. A known limit, to be written in `docs/guide/background-work.md` (there is no separate repair guide) with the code.
      - *Red tests to add, each to be written, not dropped:* an author two spaces list, covered and named nowhere, is written; one listed by a single space but not proved is written; one no head lists any more, its space moved on, is written (the coordinator's third); a proof that must not be accepted, four ways: a member's answer that calls a known node's id its own, a proofs file altered or sealed by another node, an older copy of the directory put back, and a kept proof that a later reading contradicts. Each is written, never answered "over".
    - **The delete's record: the coordinator's three conditions (28 December).**
      1. *A delete that comes before the object itself.* By reading it can happen: the repeat places DATA on a member that never held it when too few hold it (`claim_on_members`, distributed_store.cpp:2840-2845), and offers a member every CONTROL object it lacks. So the record is left for **every object the delete names on that member, held or not**. Red wanted: `ALateRepeatOfAClaimDoesNotBringWhatADeleteNamedBeforeTheObjectCame` (id 101).
      2. *The record matches only claims the delete's clock covers.* A later commit that names the object again, before any listing covers the record, is owed and paid: `ALaterCommitIsStillPaidWhereADeleteCameBeforeItsHead` (id 102). By reading a guard, green today; to be seen red under a break of the fix that matches any number.
      3. *Bounded and visible.* A record that no listing covers within the collection grace is counted apart in the operator's figure, with its age, so a member that never lists that space is seen. Its red test needs the figure's declaration, so it is written with the code.
      - *Covered by what (settled by reading, 28 December):* by the authors in the delete's clock. An author is a fresh random id for each chain (`Dot`, record.h:148), and one found in two spaces is clocked at zero in the release's listing (register_reachability.cpp:620). So the record is covered once a complete listing's own clock gives every author in it at least its number; no space is needed in the message. The release's clock will not do here either (zero with several heads): each space's own clock is what is asked, as for check (2).
      - *Still open:* an entry no listing can ever cover (a node id from an old claim, or a space this member never opens) would stay for good, and condition 3 only counts it. That is growth with no removal, so its end must be designed, not only shown. Also where the record's time is kept: by reading, `ObjectState` already holds one time (`put_again_ms`), and a second beside it is the likely place. Both go to the coordinator before code.
      - Cases 100 to 102 share one setup and are written and pushed on `feature/space-references`; nothing of them is compiled or run.
    - *Condition 4 becomes narrow:* only a record left by a caller's delete is kept past the object, until a listing covers it. Its count is the operator's figure.
    - *A second place with the same window, DATA:* `claim_on_members` calls `retain_data` for what too few hold (distributed_store.cpp:2842), which places the bytes again with `put_on` (:4326), without a condition. It goes by the new message too, and has its own red. The debt walk is sound: it claims only what the member holds, and sends no bytes (`claim_step`, :2908).
  - *Red tests first, both red every time with the fix out:* a gate between the read and the write with the removal on this node; the same with the removal on another member. Then the fix on every node, and this node left out of the repeat besides (space.cpp:900 has claimed here already; the coordinator does not object).
- **Done on `feature/space-references` since (tip `41f19a8c`, pushed, nothing compiled or run):** the owed copies mend (`abf19c3a`); the count in the two lost-node cases (`1b06360a`); the frame class check (`41f19a8c`): both cluster fixtures give each store a `CheckedContext` (`dagda/test/fixtures/checked_context.h`) that checks every call the store makes against its type's registration and fails the case, whichever case it is; `StoreFrameClasses.ACallInAClassItsTypeRefusesIsSeen` sees it bite; the ticket case's class (cause 5). The check covers what the suite's cluster cases send, not a list. Its red: the four owed-copy cases with `abf19c3a`'s line put back must also report the refused class. It matches Dannan `f84d4f5f`: a later Dannan's `Context::shares()` needs one more forward, and the older prefix will not compile it.
- **The test mends for causes 6 to 10 and 12 are written (`feature/space-references`, two commits after `41f19a8c`), nothing compiled or run.** Causes 6 and 7: the ledger's files fail with its log (Dannan's `FaultingFileSystem` on `retention/`), and 8192 objects make the checkpoint due. Causes 8 to 10: `Space::set_aside`; the accepted head (`accepted_head`), not the decoded view. Cause 12, as the coordinator agreed: `before_the_second`'s claim ends under the single head and is asserted gone before the second head exists; while two stand it alone goes, and both other objects keep their claims and stay.
  - *The break each must be seen red under:* 6, `settle_claims_locked` without its look at the log's losses; 7, `retain_named_locked` without `checkpoint_if_due_locked`; 8, `Exchange::closed_puts` without its check that every accepted head is usable; 9, facts taken without comparing their head; 10, `reddeliver`'s break; 12, `release` lowering each author to the head's own clock with several heads (register_reachability.cpp:592); 5, a frame class put back to control.
- **The two unsteady cases have their causes, by reading, and are forced (28 December; written, nothing compiled or run).**
  - `WhatAMergeBringsStays...`: **product fault, by hash order.** The lower hash is a merge's primary, and a merge claims only what it changes against the primary. With the peer's head the primary it changes nothing, so what that head brought is never claimed here; and a node with no owner sweeps only what was claimed here and released (`ensure_collector_locked`, node.cpp:972), so the object stays for good. It is not freed too early: space is lost. The case now picks the order: the old name has this node's head the primary, `WhatAMergeBringsStaysWithThePeersHeadThePrimary` the peer's, and both ask that the object is claimed once the merge is published. The second is **red by design until draft 3's arrival walk** (what a head names, held and unclaimed here, is claimed under that head's dot), which makes the merge independent of the order.
  - `SoonerEveryRead...`: the late claimer. The case waits for the repeats before it loses the root. The fault has its own two gated cases, both to be red every time until fix A: `ALateRepeatOfAClaimDoesNotBringBackWhatWasRemovedHere` and `...WhatAMemberRemoved` (hook `DistributedStoreOptions::claim_repeat_trace`).
  - **Decided (the coordinator, 28 December): the merge-order fault waits for the arrival walk,** no separate mend: it leaks space and loses no data. Two conditions. (1) **Old data:** stores written by 0.7.0 and 0.8.6 already hold objects stranded this way; the upgrade finds and settles them. The joint upgrade run gets a case: an object the old line stranded is freed after the upgrade, and nothing named is freed. (2) The order case stays red by design, listed under the walk's step.
    - *By reading, the walk and the first complete list do not free them by themselves* (node.cpp:973-978 sweeps, with no owner, only what was claimed here and since released). **My first rule for it, "once every space on this disk has done its list", was wrong:** a copy placed here for a space not on this disk looks the same, and would be freed (found by the coordinator, 28 December). Proposed instead: every member is asked about the object; draft 3, "What local state cannot say". **Agreed by the coordinator, 28 December,** with these added: the free is decided again under the object's lock (nothing reached it since the round began, every answer younger than the grace, every member known at that moment has answered); the operator also sees the undelivered debts of the first complete lists. Case D is now a test. No code yet: it goes with the collection rule, red tests first.
    - *A commit over a missing object* (a put without a hold, collected before its commit): **a fault of its own, for 0.9.0, found by reading (28 December).** DATA is refused, but the refusal is a fixed text that does not say which object (space.cpp:893-896). **CONTROL a value names is not refused at all:** `DistributedStore::retain_control` drops what it cannot make local and answers "held here" even when it dropped everything (distributed_store.cpp:4710-4719), `StoreClaimBarrier::retain_control_here` passes on only that answer, and `Introduced::brought` holds DATA alone, so the commit is published over an object nobody holds. Red tests written, not compiled: `NodeDeclaredSpaces.ACommitOverAMissingDataObjectIsRefusedAndSaysWhich` and `...ControlObject...`; expected red 2 of 2. The mend: what the parent already named stays unchecked (its holder may be away); a CONTROL object newly brought must be held by a node present, as DATA is; both refusals name the objects. After the runs are read, before draft 3's own code.
      - **The released lines have it too (read 28 December, 0.7.0 `8c91c37f` and 0.8.6 `905cb87f`):** the same drop and the same "held here" answer (distributed_store.cpp:3209-3210 and :3393-3394). There, a commit's own tree nodes are not checked either; that check exists only on 0.9.0's line. Register spaces stage DATA alone, so only their tree nodes are exposed. Exposed by name: a hosted system with its own map (Ilmarinen's repository shards name pack indexes as CONTROL) and one that asks for the claim itself and trusts `held_here` (Macha, which also registers an owner, so its CONTROL is swept). DATA newly brought is refused on both.
      - **0.5.1 (`34a8d3a0`) and 0.6.1 (`dd2e65c9`) have it too:** 0.5.1 at distributed_store.cpp:3038-3039; 0.6.1's store and space files are 0.7.0's, byte for byte.
      - **Corrected (28 December): Macha is less exposed than said above.** Its barrier fetches each tree node, manifest and changed shard before it claims, and throws when one cannot be had. What gets past is an object lost between that and the claim, and a merge's tombstone batch that only the other head named.
      - A direct caller is told already on the 0.9.0 line: `unheld` names the CONTROL objects this node lacks and could not fetch (distributed_store.cpp:4834-4843). The barrier inside a commit does not use it; that is the mend left. What Macha changes: `TODO/2026-12-28-macha-control-evidence.md`.
      - **Decided (the maintainer, through the coordinator, 28 December):** Macha's session checks its live nodes, read only. The coordinator has given it the corrected scope and the note. Nothing for Dagda to do there.
      - Guards written (`a5a2a1ea`, not compiled), green today: `ACommitThatStillNames{Data,Control}WhoseHolderIsAwayIsMade`. Each is to be seen red with the parent's objects checked too. The evidence for a direct caller has its case already (`context_test.cpp:150-167`). The fault's tests are complete; the mend comes after the runs are read.
      - The operator's check for old data is in 0.9.0: draft 3, "Heads that name what nobody holds"; upgrade case F.
- **The Dannan commit that turns `AgreeFounding.ALoneGenesisNode...` green is `f84d4f5f` itself** ("Recover a restored node by the members that answer, and a lone node on its operator's word"). The older prefix (`/root/dagda-0160c`) is Dannan `2cede831`, from before it. The prefix is moved: Dannan `f84d4f5f` is built for the run below at `/srv/dagda-mends/prefix/usr` on build-host-3.
- **Three more cases for the late claimer (`ac98b368`, pushed; nothing compiled or run).** Red today: `ALateRepeatOfAClaimDoesNotPlaceAgainTheDataAMemberRemoved` (the hook now also stops before a member is asked for each DATA object). Guards, green today and to be seen red under a break of fix A: `ALaterCommitThatNamesTheObjectAgainIsStillPaidOnAMemberThatRemovedIt` (break: "over" answered for the later number too) and `ALateRepeatStillBringsAMemberWhatAnotherSpaceThereNames` (break: only the claim's own space asked). Still to write, with the new message: a delete that arrives before its head, a check that cannot run answers an error, an old frame refused.
- **Next, in order:** read build-host-4's named cases and the suite after them; then the late claimer: its two checks are settled (above); the rest of its reds, the DATA placement's among them, then its fix (A).
- **Every older tar in the queues that holds `heads_record_test.cpp` or `node_declared_spaces_test.cpp` needs both mends (`e86efe29`, `c5d42143`).**
**build-host-4, done, claim released:** the 32 cases, one process each, on `65a676af`'s product code with one test file mended (`/root/dagda-stage1/folder3`): **28 count as red, 4 do not.** Copy count 20 of 21; missing folder 5 of 6; CONTROL gap 3 of 5. Not counted: (a) `MigrateCopies.ACopyThatDoesNotOpenIsNoCopyAndIsNamedWithItsNode` crashed, mended `a5fa708f`, not run since; (b) `StoreRepair.APutToANodeWithNoDiskIsRefusedAsUnavailableNotFull` failed in its own setup: the fixture's `converged()` wants capacity from every hosting node and a node with no disk has none, so the case never reached its put; (c) `SimStore.AnAuthorStoppedBeforeItDeliversLeavesNoPeerWithoutItsControlObjects` failed because it asks the restarted node 2 for its view before there is one; (d) `SimStore.TheControlObjectsOfCommitsReachAMemberThatWasAway` **passed**: in that case a member that was away gets every CONTROL object, so the reading that said it would not is wrong there. What the CONTROL reds show: a member that joins after the commits gets the tree and 4 of the 8 objects the values name (a real gap); copies removed on a member come back with no read, and only the count is absent; no count of an offer not taken. The gap's design is to be read again against this before any code. **When the hold lifts, first:** mend (b) and (c), then re-cut `count.tar` from the tip (it is `65a676af`, before the mend), then `runcount.sh`: expected `count 0; suites 1; drops 1; shadow 1`, the suites' one failure `Node.OpensAndStopsInOrder...`, the drops tests 18 and 19 red (2 of 3; the store at its limit passes). Then the CONTROL gap's product code, if it is still wanted.
**The copy-count compare tool, on `feature/space-references`** (the maintainer's order: the count is made at the 0.9.0 move, before anything changes). Code, tool option, man page, `docs/migration.md` and step 3 of the move in `docs/guide/upgrade.md` written: `c73548e5`, `7d5bef41`, `9e307eac`, pushed to both; **not compiled yet**, and its 21 cases (`c0bafd10`) not yet seen red.
- `dagda-migrate --count-copies FILE` (once for each node) `[--data-copies N] [--control-copies N]`; library `migrate::count_copies`. No new pass over the disks: it reads the manifests `--write-manifest` makes, one from each node, all stopped.
- **The 0.7.0 and 0.8.6 tools write the same manifest format (version 2),** so the release already installed makes the manifests, before the custody upgrade or anything else changes; only the count needs the new tool. To be proved with a manifest each release wrote, in the cross-version harness.
- A copy counts only when the pass opened it under the state's own layout, where the store would look for it. A cache is no copy. A bad copy is named with its node. Bad copies alone do not fail the count; the summary and their own lines show them.
- Fails, by name: a claimed object no node holds; one with fewer copies than wanted (2 unless told, or 1 for one node alone); anything a pass could not check. An object nothing claims is counted, and is no fault.
- Refused: two manifests of one node, another cluster key or domain, no node id, more copies wanted than nodes.
- **The claims journal is replayed exactly** (changed from "a claim in the journal counts even if released"). A stop leaves its last releases in the journal alone, and what they let go may be gone from every disk: read without them, each would be a false loss and stop the upgrade. The rules are pure functions in `ledger::retention_format`, which the ledger and the count both use.
- The merge is over each node's sorted ids, held in memory: some tens of bytes a copy and a claim, any number of nodes.
**CONTROL copies missing on the live nodes (27 December).** A read-only census by Ilmarinen, 92,706 ids: the node that joined last lacks 45,101, the others 339, 1,024 and 987; **1,077 ids are on one node only** (890, 110 and 77); no bad header, no remove record. The id lists are Ilmarinen's, local, never committed.
- By reading 0.7.0, not reproduced: what a commit owes its peers is held in memory and offered once, so a stop before delivery or a peer away loses it (logged at debug). A peer accepting the newest head fetches only what that head changed against its parent, so **an object from an earlier commit that the newest head still names can stay on its author alone.** Failed or unchanged attempts leave harmless garbage the same way. No path was found that gives a joining node the older objects by itself.
- Not known: whether a head names any of the 1,077. Asked of Ilmarinen: walk the heads and intersect, read-only. Advised to the coordinator: if any are named, the holder offers those ids by the existing CONTROL offer, a live act for the maintainer's yes; until then none of the three holders is wiped, reinstalled or retired.
- **Decided (the coordinator): a node whose memory cannot hold an extent of a class opens and serves.** It logs one ERROR naming the class, the extent and the
  room, publishes the same (`store.memory_never_fits`, empty when none is short; the name is agreed), and refuses that class's reads at once by
  name (`ReadEnd::no_memory`). Refusing to open would leave a small node down after an upgrade that found it running. Dannan's `Budget::declare` throws when a class cannot hold
  one unit, which is the check. Tests written, not compiled: `StoreMemoryWait.ANodeWhoseMemoryCannotHoldAnExtentOfAClassOpensAndSaysSo`, `.ANodeWithRoomForEveryClassSaysNoneIsShort` (both red until the code).
- **The upgrade guide's text for condition 3 lands with the facts file and shadow code**, not before: today 0.8.x refuses a 0.9.0 state by its
  marker, as the guide says.
- **For 0.9.0 (accepted by the coordinator):** check our line, then red tests first: (i) a node away at a commit gets its CONTROL objects after it returns, with no read and no operator; (ii) a node that missed them, or joined later, gets them through repair without a read, the missing copy counted and visible to the operator; (iii) several commits, the author stopped before delivery and started again, and all the newest head names reaches the peers (added here, told to the coordinator). The "peer away" log becomes a counted warning.
  - **Design of its code (from reading, 27 December, about 23:35Z; nothing written, waits for the five cases to be seen red):**
    (a) *What is there already.* `Repair::claim_walks` (dagda/store/repair.cpp:257) walks the CONTROL ids claimed here (`_control_walk`,
    `ledger::ClaimWalk`, claim_walk.h) and restores what is missing by `ensure_control_local`, on repair's credit. So a claimed object that
    is lost is fetched; it is not counted for an operator, and the form it calls has no deadline. A node that was away or joined late has the
    head and no claims, so nothing walks what the head names: that is the hole. DATA has the other half, `AvailabilityService::missing_here()`
    (`Repair::lists`, repair.cpp:280), and CONTROL has none.
    **Settled 28 December, about 11:30Z, from reading `Repair` and `AvailabilityService`; no code yet. Where it differs from (b) and (c) below, this stands:**
    - *Place.* A step of `Repair` (`store/repair.cpp`), after `claim_walks()` in `pass()`, and public like the others for an owner's own pass. No new class, no new thread.
    - *List.* `inventory->not_held(control, ledger.held_view(control).trie->parts())`, made again only when the inventory handle or CONTROL's held identity changes, and never while the store is being seeded (as availability.cpp:133). It is made before the quiet and share gates, so the count is right on a node that is cut off, busy or quiet.
    - *Count.* `control_missing` is that list joined with the CONTROL claims the claim walk found missing in its last whole round, each id once. Beside it a status says whether the inventory it rests on is complete, or that there is none yet.
    - *Fetch.* At most 16 a step from a cursor, ended early when the turn must yield. Peers are asked in turn, not all at once (that would send a copy from every peer), under one deadline for the whole fetch: `pull` gains a bound. Needs credit above zero and is charged the bytes that came, not a whole extent, or small objects would refill at two a second.
    - *A miss.* The cursor goes on; a round that left any is tried again on the retry policy (`availability`'s floor and ceiling) or at the next event, and the first retry goes into `_quiescent_until`. WARN by name at most once a minute. The list joins `quiet_on`, so repair is never quiet on a list it has not walked.
    - *To check while writing:* `delete_stress_test.cpp`:709-728 drives the steps by itself; `docs/guide/background-work.md`:60 and `docs/guide/upgrade.md`:115 list the figures and gain these.
    (b) *What to add.* A second CONTROL walk beside the first, over the CONTROL ids of the last published inventory (`ObjectLedger::inventory()`,
    contract/object_ledger.h), with its own cursor, through the same `Restorer` and credit, each fetch with a deadline. A failed head walk
    publishes nothing, so the last whole inventory stands. One that no member has is a WARN by name, at most one a minute, as
    `note_unsourceable` (distributed_store.cpp:5298), and stays counted. The list is
    `ReferencedSets::not_held(control, held view)` (contract/horizon.cpp:87), a diff, with `held_view` from the ledger. To check: whether an inventory is built at all on a node with no provider and only declared spaces. (c) *Counts.* `dagda.store.control_missing` is how many are
    missing now, by both walks and each id once, not a running total: a walk's whole round replaces its part. (d) *Offers.* `Exchange::offer_to_all` (exchange.cpp:2011): an atomic beside `_announcements`
    (exchange.h:617), published at node.cpp:2032 as `head_offers_deferred`; both debug lines become WARN, at most one a minute a space, and
    name the peer by node id, not by host. A stop is not counted. The count is published at 0 from the start.
- **Our line, by reading `feature/space-references` (27 December, not yet a test).** Better than 0.7.0: claims and copies owed to members are durable debts and outlive the writer's restart, and a node accepting a head fetches every tree node changed since its own head, not only the last head's (`Space::hold_beyond_own`). What is left:
  - a node new to a space (own generation 0 or 1) takes only what the last head introduced;
  - `hold_beyond_own` fetches tree nodes only: a CONTROL object named by a value and absent is neither fetched nor reported;
  - the walk of the claims owed keeps only the ids the member already holds (`DistributedStore::claim_step`), so an object the member lacks is passed over in silence and the walk still ends as "every claim made here is made";
  - failures in `offer_to_all` and `claims_loop` are logged at debug and counted nowhere.
  - a debt for the CONTROL object itself (`note_control_owed`, kind offer) is recorded only by a host's own `Context::control().offer`. A commit's nodes go out with the head, once (`Exchange::offer_to_all`); only the claims on them are durable (`retain_on_peers` to `retain_control`).
  - a commit's claim sends the object with it (`retain_control`), but seeks only `metadata_write_copies` members, and `settle_control_owed` drops the debt once enough hold it. So a member that was away while enough others were present, or that joins later, is owed nothing.
  - **Red tests written, `91def661`, pushed to both; in `runfolder.sh` on build-host-4** (the run of their own stopped at the compile fault above, no case run). Five in `sim_store_test.cpp` over `CommittedControl`, no read in any: `TheControlObjectsOfCommitsReachAMemberThatWasAway`, `AMemberThatJoinsAfterTheCommitsGetsEveryControlObjectTheHeadNames`, `AnAuthorStoppedBeforeItDeliversLeavesNoPeerWithoutItsControlObjects`, `AControlObjectAMemberLacksIsCountedAndRepairedWithNoRead`, `AHeadOfferAPeerDoesNotTakeIsCounted`. Each must fail on what it names, not on its set-up.
  - Agreed by the coordinator (28 December): the two counts' names, `store.control_missing` (falls to 0 when repaired) and `heads.<space>.head_offers_deferred` (with a WARN in place of the debug line).
- Ilmarinen writes a read-only tool that lists every CONTROL id the live heads name; running it on a live node waits for the maintainer's yes, through the coordinator. Told to it (22:55Z), from reading 0.7.0: a commit is in `history.log` before it is accepted, so an accepted head need not be a tip; walk every entry and `checkpoint.meta`, count a missing tree node as "incomplete", follow the CONTROL objects values name, and check claims before calling anything garbage. Its design is checked (22:58Z): the lease space names nothing; either copy order is safe; a cut last frame may be an append in progress, so copy again; a tree node missing on one node counts as read when another node read it whole.
**Running, each under its claim:** build-host-4, `runfolder.sh`, `runfolder2.sh`, then `runcount.sh` (above); then sync, probe, owed, held, closed, mark, named. build-host-2, `run7e.sh`. run7d has ended as designed (red 4 of 5; green 1022 of 1024, `NodeDeclaredSpaces` 13 of 13; failed: the starvation case and the known red `WithACommitBeforeEveryPass...`), counted once the starvation case's mend is proven.
**The starvation case's fault is the case's own, by reading (27 December, 22:50Z); its proof is to run.** `NodeMaintenance.ACommitBeforeEveryPassStarvesNoGroupBesideAUser` timed out with every count at 0. The loop looks at the node's time once an interval of real time and passes when that time has reached what is due. Only the case's owner moves the stepped time, and only a pass asks the owner. So when the first pass comes before the registration, nothing is due ever again. A real clock moves by itself, so the product has no such fault. Mended on `feature/space-references`, `4dff3e17`: the order is forced (register after the first pass) and the time is moved once after it. Owed, on a claimed host: the forced order without that move (`build/scratch/starve/red_node_maintenance_test.cpp`) fails with every count at 0; with it, it passes. **The trees of run7d to run7g hold the old case, so it can still time out there: count it apart, by this name.**
**After it, in order:** (a) those counts; (b) a node whose settings a class can never meet is told so at start (`Budget::declare`); (c) a bad CONTROL copy whose refetch fails is still named; then the code of all of them.
**Tests 18 and 19 of the collection rethink are written** (`05da1007`, not yet run): `StoreRepair.AClaimMadeWhileASurplusCopyWaitsToBeDroppedKeepsIt` (the wait forced by taking every DATA slot while the copy is on its way); `StoreLocalStore.APutRefusedForRoomLeavesTheBadLooseCopyItWouldReplace` (disk and own limit) with its guard `AStoreAtItsLimitStillReplacesABadLooseCopy`: the replacement takes the old copy's place, so a store at its limit must still mend one. Test 20 is written: `b54d1725`'s two cases pin the claims that name no space; `65a676af` adds `LedgerShadowClaims.ANamedClaimWhoseShadowHasNoRoomIsRefusedBeforeItIsJournalled` (red: the shadow goes into a record the released builds bound, so a named claim whose shadow does not fit must be refused with it) and the guard `LedgerNamedClaims.AReleaseUnderALongMarkTakesTheClaimsAndReopens`. The shadow's red count is now 17. Still to write: 5, 7 to 15, the rest of 16 and 17.
**What the code must do:** refuse at once, by name and counted, a read its class can never hold; one wait in place of 25 ms slices, ended by the release or by `Budget::wake()`; memory before DATA credit; a deadline on every background read; WARN and a count for each bad local copy replaced, by a put or a fetch, DATA and CONTROL (test 23). Open in the design: a caller that cancels sets only a flag, so either the read notices it by itself or the cancel gains a wake.

**What was found about the live line's waits (0.7.0 on Dannan 0.14.1, by reading and from the hosts' figures):**
- One stuck read counts about 12000 waits in 300 s, one per 25 ms slice. Only `settle_owed` and `catch_up` read there with no deadline, and one such read holds up the owed pass.
- Probable cause on the short node: Dannan's transfer pool keeps idle buffers charged as speculative, up to 256 MiB, and that node's speculative share is 64 MiB. Mended in Dannan 0.16.0 (idle buffers give way to `acquire()`; `reserve()` and the ceiling's refusal too). The three larger nodes have no waits.
- Repair there takes no retained memory of ours, so a shortfall should heal, slowed by the DATA place a stuck read holds. A speculative reply is charged fragment by fragment and counts in the share until it is let go.
- A foreground read refused memory ends as timed out with a deadline, and as "unavailable" with none or when the budget is stopping.
- The kept logs of all four nodes report no DATA object unreadable or without a source, and no kernel read error. That is not a count of copies. One node's 775 failed control writes (26 December) came from the old 4 GiB control cap; another could not fetch 6 CONTROL objects on 6 and 10 December, unexplained.
**Copies are counted at the 0.9.0 move (the maintainer through LDC, 27 December, about 21:50Z), before anything changes:** every node stopped, `dagda-migrate --write-manifest` on each, and a compare tool of ours over the manifests, to be written test first and put in the upgrade steps. It covers CONTROL as well as DATA: six CONTROL ids one node could not fetch on 6 and 10 December are to be answered there (ids with Ilmarinen). To check first: whether the manifest lists every held id of both. **With the maintainer through LDC:** more memory or a smaller pool bound on the short node.
**Is a CONTROL id held here?** 0.7.0 answers it already: `Context::control().has(id)`, this node only, no peer asked, nothing changed. `get(id)` checks the bytes too, and may record a loose file the ledger does not list. There is no operator route; a host shows it. So 0.9.0 needs no new call (told to LDC and Ilmarinen).
**The second history rewrite is done** (28 December, `COMPLETED.md`). Never push a commit of the old history (old tip `d455c8d2`).

**Condition 3 is decided:** the head record stays in the released form; the new facts go in a file of the space's own, rebuilt by the new build itself when missing (note, tests 21 and 22). Its product code may start once those tests are written red. **They are written and seen red (`COMPLETED.md`). The product code for the facts file is the work in hand: its design (one statement for the space, valid while every head it was learnt beside is known here; written at a pass and at a clean stop, never by a commit) and the places to change are the last section of the note.**
**The record's limit, live:** the host has no reachability provider in 0.1.3, so it releases by no clock and the fault cannot happen there now; the size of the live heads' clocks is asked of Ilmarinen (note, condition 2, point 6).
**Flaky by node id (the coordinator), checked by reading, 2026-12-27:** no other case that counts calls assumes a peer order. Each has two nodes, or asks every peer, or takes its order from `active()` or `ranked()`, or tries each peer in turn. Only `StoreUnkept.AMoreThanOneBatchIsAskedInBatches` did, and it is changed. Stage 2 counts as green only once that changed case has run.
**A put over a loose copy it cannot read:** the old copy is removed before the new one is known to fit, in 0.7.0, 0.8.6 and our line, so a passing read error and then no room, the store's own cap included, leaves neither (test 19).
**build-host-4:** the put's claim in its message ran as expected (red 3 of 3, 4 of 5, 4 of 4; green 12 of 12), but its store suite, 499 ran, 497 passed, 1 skipped, has **1 failed: `StoreUnkept.AMoreThanOneBatchIsAskedInBatches`** (4 calls, 3 expected). Cause, by reading: peers are asked in the order of a table keyed by random node ids, and the case held only if the peer with the claim came first. The code is right; the case now claims on both peers, the count unchanged. It still has to run. The first shadow build failed on a compile fault of stage 2 (`context.cpp`, mended in `198a0f23`). **Every tar still queued there (sync, probe, owed, held, closed, mark, named) was cut before that fix: put it in each before running it.**

**THE COLLECTION RULE IS REOPENED (the maintainer, 2026-12-27, about 20:50Z, by the question tool here).** On the state's v20 marker the coordinator relayed their word: "FFS. Old data needs to work and be safe. New data needs to be safe. Get Dagda to rethink and sort it out." Asked how wide the rethink goes, they chose "The whole collection rule" (over the marker alone, or stage 2's claims too), and "Tidy up first, then start".
So: **no code of stage 3, and no further code of stage 2, until a design note is agreed.** The note goes to the coordinator first; questions go to it, in batches. What is written and running (the table below) carries on to its counts, as evidence of what exists; none of it is settled design any more. The conditions the new design must meet are under "Decisions", first entry.

**The rewritten history is on GitHub and on the forge** (`COMPLETED.md`). Never push a ref from before it. The six held branches (audit-bugs, caught-up, lease-release, no-advert-loop, no-polls, register-gc) are on the forge only,
never GitHub; apart from them the two are equal, the forge's `github-pull/1` and `/2` having been deleted on the maintainer's word (16:57Z). Ordinary pushes go to both, never forced. Kept on the old history on purpose:
`build/wt-bounded` (detached, an unresolved conflict of 8 files), `build/wt-050`, `build/wt-070`, two worktrees of another session, `refs/backup`. `build/wt-heal085` keeps its uncommitted test edit. Left: my old clones on the
build hosts deleted; GitHub's own two merged pull request refs, which only GitHub can remove, are with the coordinator.

**Stage 1 (renewals): its named cases pass** (`COMPLETED.md`), reported to the coordinator. The 46 fixture cases and the restamp case the coordinator asked for have now run and passed (`runput2.sh`'s head suites, none skipped). One condition to hold to: a renewed loose object's time has no barrier of its own, so **stage 1 never reaches a live node without stage 2's put claim**.

**In hand: stage 2 on feature/space-references** (pushed, tip `8e94086e`). Done: the ledger's named claims and their migration (`COMPLETED.md`). Written and not yet green: everything in the table, run one after the other
on build-host-4 in `/root/dagda-stage1` (one tree, two cores), scripts and trees there. `runtip.sh` ended at 19:54Z: the whole branch at `4ed8423d` builds, 191 of 191, no error; its warnings are mended (`1955f3f8`, `445882b4`), and the fuzz targets compiled in it. `runput2.sh` runs since 19:55Z. The table's other scripts follow it, in order.

The holder's question is written (red `338491d4`, `b1d2ea12`; code `b8c8fe0c`), never compiled: `Exchange::closed_puts` and `Exchange::authors_answer`, `NodeClosedPuts` 9 cases, all of which fail on the red tree.

| Script | What it proves | Expected exit file |
|---|---|---|
| `runsync.sh` | a put's claim is durable before its ticket is; the mended moved checkpoint (`9f9aec09`) | `sync.exit`: redsync 1 (8 of 10); greensync 0; suite 0 |
| `runprobe.sh` | a barrier's probe makes the claim again | `probe.exit`: redprobe 1 (4 of 4); greenprobe 0; suite 0 |
| `runowed.sh` | what is owed under a claim is paid under it, and plainly once its number is closed (`655e6d90`, `6bfd0323` red; `63a93135`, `07d4f767` code) | `owed.exit`: redowed 1 (9 of 10); looseowed 1; greenowed 0 (10); suite 0 |
| `runheld.sh` (trees `1955f3f8` and `772f2f98`) | what is put under a writer's hold is claimed for it everywhere it is counted | `held.exit`: redheld 1 (7 of 7 of `NodeHeldPuts` without the threads case); redthreads 1 (`SeveralThreadsAddToOneHold` alone: a race, it may crash); greenheld 0 (8, and `ContextAfterStop.*`); suite 0 |
| `runclosed.sh` (trees `b1d2ea12` and `b8c8fe0c`) | which puts a holder may take as closed | `closedq.exit`: redclosedq 1 (9 of 9 of `NodeClosedPuts`); greenclosedq 0 (9, and the messages' cases); suite 0 |
| `runmark.sh` (trees `94a921e4` and `445882b4`) | the state's marker: v20 before a claim names its space | `mark.exit`: redmark 1 (8 of 8); greenmark 0 |
| `runnamed.sh` (trees `df832a1c` and the tip, both with the tip's declared-spaces cases) | a claim that names its space counts wherever claims are asked | `named.exit`: rednamed 1 (6 of 6); greennamed 0; suite 0: the whole suite, all targets, once and at the tip |

`runput2.sh` ended at 20:17Z: every named step as designed (`COMPLETED.md`); `runwire.sh` after it (`COMPLETED.md`). **Its head suites have 10 failures, all `NodeDeclaredSpaces.Sooner*`: the cause is found on reading, in the tests and not in Dagda, and mended (`07fe0ff2`, not compiled).**
The spaces' CONTROL epoch stands one `retry_window` of the passes' own (steady) time, and a removal needs a later epoch than the first sighting. These cases set a window of 5 minutes and stepped the wall alone, so the epoch never moved; every other case of the file has a window of 0. They now step both clocks (`MaintenanceOptions::time`). Behind it stood a second fault: `SoonerWhatWasPutAgainOnOneMemberStaysOnBoth` put straight into the local store, which records no put again; it now makes the host's own call.
Proof still owed: the 10 green in `runnamed.sh`'s suite. The trees shipped for `runnamed.sh` (green) and `run7g.sh` (red7g5, red7g6, green7g) carry the mend; the suites of the scripts between them do not, and will show the same 10.
**The named-claims fault is mended in code** (red `df832a1c`, code `1620d677`; not compiled, `runnamed.sh`): `unkept_here` and `remove_here` could let go of an object kept only by a claim that names its space; three more never freed what such claims had released. New question `ClaimStore::released`. In the CONTROL checks the claims are read before the put-again time, so a put that claims in between is seen by its time. The node's own case is `NodeDeclaredSpaces.SoonerAClaimThatNamesItsSpaceOnOneMemberKeepsItOnBoth`, in the same run.
- Left, not a removal, for stage 3: the claims reply and repair's use of it (store/storage_server.cpp, store/distributed_store.cpp) carry plain claims only, so a copy repair makes has no named claim. The inventory keeps it once a head names it.
No commit from `db4f520f` up to `4ed8423d` builds whole by itself; the mends are `990be292`, `989c6b5e`, `4ed8423d` and in every shipped tree.
**Next, in order:** (0) the design note of the reopened collection rule is written, `TODO/2026-12-27-collection-rethink.md` (draft 3: a shadow of every named claim in the ledger every release reads; removal by claims alone; no marker), sent to the coordinator 2026-12-27 and AGREED IN DIRECTION by it the same evening (the shadow claim, release per space, removal by claims alone): write the red tests now; before any product code its five conditions, recorded in the note under "The coordinator's conditions" (the shadow's origin reserved by construction; test 1 against 0.7.0 and the latest 0.8.x with every removal path of both read and listed; the two items to verify settled and written in the upgrade guide; whether every path to 0.9.0 passes a found-over, with a test; test 13, shrinking in ordinary running on 0.7.0 data). Its answers to the two questions: the way back is offered, as preserved metadata that holds its own claims and ends by itself after the grace, a revert refused by name after; scratch bytes under an older build go by that build's grace; (1) the red tests 1 to 13, their counts to the coordinator as they come, then the code; **Conditions 2 and 3 are read and written in the note** (the removal-path table of 0.7.0 and 0.8.6; two faults of our own line found on the way, tests 18 and 19, and the record's limit, test 20; and an open question on what an older build does with a new head record). **Done since: condition 4 answered in the note (no: a waiting node and a cluster of one run 0.9.0 with no act, so the hold is keyed on a per-space fact "caught up at head H", tests 14 and 15); tests 13 to 17 added to the note's list; condition 1's design written there (the draw refuses the origin, the shadow's sequence starts at 2^63, a state with shadows and no named ledgers is refused).** **The first red file is written: `dagda/test/ledger_shadow_claims_test.cpp` on `feature/space-references` (`bb19565a`, 16 cases under `LedgerShadowClaims`, not yet compiled or run). Its run is `build/scratch/runshadow.sh`, on build-host-4 in `/root/dagda-stage1` straight after `runwire.sh` and ahead of the rest of that queue; expected `shadow.exit` " redshadow 1; " with 16 ran, 16 failed; the count goes to the coordinator.** Next: the collector and node cases (tests 5, 7 to 15, 18 to 20), then the cross-version harness for test 1. What the first file is: `dagda/test/ledger_shadow_claims_test.cpp` in `build/wt-spacerefs` (tests 2, 3, 4, 6 and the ledger parts of 16 and 17, read through `claims().adds`, which reads the old ledger alone; fixture and style as `ledger_named_claims_test.cpp`), built and run on a claimed Pi, the count to the coordinator; then the cross-version harness for test 1 (the released test binary of 0.7.0 and of 0.8.6 over a state the new build wrote). Then the state's v20 marker (red `94a921e4`, code `30a00a01`) is dropped by the note if agreed, its run last in the table; (2) the runs' counts to `COMPLETED.md` and the coordinator. R17's own case is written: `HeadsRecord.AnAuthorDroppedIsANoughtBesideADeltaAndNowhereElse` (`009f3159`).

**The class placement run has ended** (counts in `COMPLETED.md`); three of its 1043 suite cases failed. `NodeMaintenance.WithACommitBeforeEveryPassWhatTheySupersedeStillGoes` is a known red. Two are to be looked at:
`NodeMaintenance.ACommitBeforeEveryPassStarvesNoGroupBesideAUser` (60 s, every count at 0: the loop never passes; see the open fault above) and `Node.OpensAndStopsInOrderOnAFreshStateAndAReopenedOne` (the stop order has
"space-founding" on one side only).

**A missing DATA folder (Tir ML's finding on 0.8.5): ruled, inside 0.9.0; see Decisions.** Red tests written, `2e3bd5bb`, pushed to both, not yet compiled or run; they follow `runcontrol.sh` in the same tree on build-host-4.
**Code written, `99967a9e` (not compiled yet):** `StoragePool::backend_states`, `dagda.storage.disk.<n>.path/.state/.why/.since_unix_ms`, the health reason and an ERROR line naming the folder, `503 storage_unavailable` for a DATA put with no disk online (local and served, both forms); `docs/guide/restore.md` says it.

- What our line does already, by reading: the node runs, never makes the folder, and its refresh loop takes up a folder that appears. What it lacks: a put with no disk online is refused as `507 storage_full` (`distributed_store.cpp:1419`, `storage_server.cpp:631`, `:637`), the log line is a warning, and neither the status nor the health text names the folder or since when.
- The cases: in `node_test.cpp`, `AMissingDataFolderIsShownToTheOperatorAsAnErrorWithSinceWhen`, `OneMissingDataFolderOfTwoIsNamedAndTheOtherTakesThePuts`, `ADurablePutWithNoDataFolderIsRefusedByName`, `ADataFolderThatAppearsLaterIsTakenUpWithNoRestart`, `ADataFolderThatLeavesIsRefusedByTheSameNameAndTakenUpAgain`; in `store_repair_test.cpp`, `APutToANodeWithNoDiskIsRefusedAsUnavailableNotFull`. All six should fail.
- Names pinned there, to be told to the coordinator: the refusal `503 storage_unavailable`; the status fields `dagda.storage.disk.<place>.path`, `.state` (online or offline), `.why`, `.since_unix_ms`. The time is this process's own: a restart starts it again.

Both designs are at the end of `TODO/2026-12-27-collection-rule.md`: "Stage 1, as designed" and "Stage 2, as designed".
**A fault found on reading, in step 7's declaration:** `TreeShape`'s `first_unsaid` gave a leaf record to the shape reader from its key, so the key was read as the value: a declaration would be refused, or
name the wrong key. Mended in `53f51fd9` (feature/space-references), not compiled. `HeadsDeclaration.*` forces it. Every queued tree on build-host-3 from run7c on
has the mend; run7b keeps one without it, and run7b ended so (`COMPLETED.md`): its green step was this fault's red. run5cd and run7a predate the function.
**Step 7's runs moved to build-host-2, two cores:** run7a is green (`COMPLETED.md`). `/root/dagda-base` there is a full copy of build-host-3's, the binary equal by checksum, compiler, libraries and Dannan prefix the same; run7b ended there at 20:37Z as designed (`COMPLETED.md`); run7c waits in the queue for two cores, then run7d to run7g and run5cd in the same tree. It has no `ccache`: `/root/dagda-base/bin` holds a pass-through one and goes first on `PATH`. Every remaining script now names Macha's fixtures. run7h is not run.
**The push of 02:26Z is done** (Decisions). Six branches never go to GitHub.
Dannan's `no_space_named` is on its develop, `130851d2`, last of cluster::Reason.

**The order (the maintainer through LDC, 2026-12-26, about 20:41Z):** "get everyone to push, then work on exclusively with
dannan, dagda, and ilmarinen until we have a stable, working, long term forge." It goes before the 4f line's build order.
Questions go to LDC in batches; every tag, bump or announcement waits for fresh yeses.

**The maintainer's answers (through LDC, 2026-12-26):** "Keep one release": no forge-only release, the forge waits for the whole
line, so nothing is paused. "Keep the wait": 0.9.0 still waits for Dannan's shares (g5), or the design that replaced them.
**Order now:** (1) build-host-3's run (below); (2) the claims proof: DONE by reading, `2026-12-13-space-reachability.md`, "Replaced before the
space was declared"; the claims stand, but prove a commit settled, not landed, and LDC accepted that wording; (3) step 7, each part red
first; (4) the CONTROL compaction mend; (5) the rest of the line in the plan's order: 5 (e) and (f) with `run5cd.sh`, 6, the
administrators' adapter, 8 to 12. Tell LDC where step 7 waits on Dannan's 4.7 model: nowhere known; only step 12 does.
Ilmarinen answered: every forge space was made after the 0.5.1 author change (its records; the rehearsal on a copy checks the
author records). Its condition, that work in flight never counts as settled, added forced test 11e: merges need a hold.
The live nodes run 0.7.0; the journal fixes shipped in 0.8.5 and are in 0.8.6.

**The whole suite over the merged base: ended (`run45b.sh`, build-host-3): 1971 ran, 6 failed; the record is in `COMPLETED.md`.** The tree it ran on holds 5a and 5b but
NOT 5c and (d), which feature/cluster-merges (`afd03cd44`) does: 29 files differ. So the class work of 5c and (d) has not been through the suite; `run5cd.sh` names its cases.
Of the six: two stay red on this Dannan, `AgreeFounding.ALoneGenesisNodeThatLostItsDisk...` (green against its `f84d4f5f`, in COMPLETED.md) and
`NodeMaintenance.WithACommitBeforeEveryPassWhatTheySupersedeStillGoes` (E (i), now ruled "Two lists agree"; built with test 12, below). Four are mended on feature/cluster-merges, tip `3a58bbea4` (local):
the founding act (a fault of ours in the product, `c8c5e9f4e`, red `2af230648`), the replaced disk's precondition (`26834970f`, LDC accepted), the starvation case's order
(`2af230648`, `3a58bbea4`), and `Node.OpensAndStops...`, whose list gains "stop space-founding" (`a7b6ff72c`, a changed expectation: the founding branch added the service, and it
stops before the storage server it was opened after; report it so to LDC). **`runfound.sh` ended 23:50Z, as expected** (red 5 of 5 failed, green 5 of 5,
suites 101 of 102, only the lone-genesis case failing; in COMPLETED.md). The mends go to the other branches with the base.

**No CLEAR** (the maintainer through LDC, 22:50Z: "No need for CLEAR. Dannan, Dagda and Ilmarinen are to continue until there is no work to do."). The
branches are still to be pushed to both remotes.
**Bounded calls: written on feature/bounded-calls (build/wt-boundcalls), run 2026-12-27: green 42 of 42, the suites 703 ran with one failure (above).** `runbound.sh` was rebuilt on whole trees, one per commit
with the held-ledger mend carried in, because its partial tars were cut from `afd03cd44` and would not fit build-host-3's older tree. It is next on build-host-3 (`runfound.exit` is there). In turn: `StoreCallBound*` red
12 of 12; the margin red 2 (the 12 pass beside it); the options red 1 (the margin's 2 pass); the dropped forms red 1; a write cancelled in the queue red 1 (all others pass); the device admission red 2; the classed
reads red 1; then all green, `ContextClassedObjects*` with them, and the store, context and simulation suites. The details and what is owed are in its block below.
**"Gone, read again" (step 7 (c), LDC's condition): written on feature/space-references, not compiled or run.** Red `4f98d2058` (1 `HeadsTree.*`
case, 4 `NodeDeclaredSpaces.Sooner*`), code `a16fbd4bb`, docs and changelog `72c8cc344`. Decided: `heads::TreeNodeUnavailable`, a `DecodeError`, is thrown
wherever a tree's node could not be had; `Space::read_failure` alone decides `read_again`, true only where a node or a head could not be had AND a head read is
no longer usable here and no newer than the committed one; six answers carry it (`HeadLookup`, `HeadListing`, `HeadChanges`, `RegisterRead`, `RegisterList`,
`RegisterChanges`). Dagda does not read again by itself: only the host knows what it had loaded. A CONTROL object got by id names no head, so its "not here" stays.
**Next:** `run7g.sh` (made, with its whole-tree tars, on build-host-3; needs `run7f.exit`; its header holds the counts expected of six red sets and the green) for all of (c); then (d) and test 12.
**(c)'s docs are done:** `2cc613c6f` on feature/space-references folds the changelog's 0.10.0 section into 0.9.0 and mends upgrade.md, restore.md, objects.md and CONTRIBUTING.md.
**For step 6 (layout v20):** `dagda/node.cpp`'s startup WARN and two expectations in `node_seams_test.cpp` still say "0.10.0"; change them there, with the changelog's and upgrade.md's v19 lines.
**build-host-2's order, one claim of 2 cores each:** run7e (runs), run7f, run7g, run5cd (which must bring its own CMake lists).
**Every public call bounded by its caller: a breach, in current work** (the maintainer through LDC, 2026-12-26: "That shouldn't be possible at all. All calls are bounded as per
the laws."). Ruled at 22:50Z: "Ship, gap recorded" (no 0.7.x patch); LDC accepts the mend. On feature/bounded-calls, red then code:
- A queued call is answered at its deadline, or by the stop, by whoever takes it out of the queue: `d7e036f90`, `8c111c484`, then `9c33791ed` (`633fc2745` mends my own fault in it, an
  empty optional read when a call has no deadline).
- The 5 s margin of the blocking forms goes: `0d58cfff6`, `d2400b188`. A zero options deadline is refused by name: `76c7c102d`, `3dca57e4b`.
- Contract 10 drops the five forms with no deadline: `82cda922e`, `801cb4b87`. This branch still answers version 9, whose hosts have those forms, so it joins the line only with contract 10.
- A write cancelled while it is queued never begins: `d101892ae`, `8970dd2ec`. Why no other call has a way to end early is under Decisions.
- Heads, registers, leases and tree reads hold, by reading; a tree node fetched for one runs on to the store's own bound.

- **Found 2026-12-26, a breach still in the new line, mended there:** `Devices::admit_data` took no wait at all (the arbiter's window, re-armed by any release, so no bound under load), and
  with one gave the device slot the whole wait again after the credit's, so up to twice the caller's figure; `Objects::cache_local` waited for room with no bound of the caller's. Red
  `e4ae91961`, `ebbd2a15d`, code `07b866ba2`: `admit_data`'s wait is always given and is one time over both, `cache_local` takes a deadline. Every other admission in the store without a
  caller's time was read: each is background work (prompt copies, local persistence, repair) or a write or read given no deadline, which no public form allows. `retain_data_here`,
  `Control::put` and `Tickets::wait`'s blocking form wait on no peer past the caller's time. `runbound.sh` now has the step `redadmit` (2 ran, 2 failed expected) before the green. Told to LDC.

The runs are done (`COMPLETED.md`); owed there: the cancelled write's red.
**Dannan's lone-genesis recovery is on its develop, `f84d4f5f`** (its suite 3336 of 3336). The founding tests pass against it, test 13 UNCHANGED (74 of 74, in COMPLETED.md).
To do when the base moves to it: `SpaceFounding.*` and the other `*DurableStore*` suites. No node that others belong with may be given `RecoverOptions{.alone = true}`; a one-node fixture that recovers an empty store needs it.
A host's operator sets `cluster.agree.recover_alone`: goes in our founding docs with the move. Still open at Dannan: a space first served after a restored node took its votes back does not recover first.
`no_space_named` is accepted, its commit to come.
**The header's fifth revision, written** (feature/cluster-contract `450e14d0c`, local; syntax check passes on build-host-3, warnings as errors): a put
names its space by the writer's hold (`ClassedWrite::hold`), or says `grace_only`, which `SpreadEvidence` echoes; neither is refused `no_space_named`, both throws.
The writes and CONTROL puts of context.h take the same two at version 10: said in the header's comment, their forms not declared yet. `no_space_named` is to go on Dannan's
list of reasons. Declaration only; no collection code.
**The header's fourth revision, written** (feature/cluster-contract `5d79eeee3`, carried to feature/bounded-calls; its syntax check passes on build-host-3, warnings as errors; local; the changed calls and the eight host answers sent to LDC at about 23:35Z).
Still owed: one syntax-only compile on a claimed Pi (g++ -std=c++20 -Wall); `ClassedObjects` and its tests are moved to the one deadline on feature/bounded-calls (red `165c00925`, the header's two commits brought over as
`5eceb7779` and `9a574cec3`, code `ca0b4c211`; `runbound.sh`'s step `redclassed`, 1 ran and 1 failed expected), not compiled;
the three questions are answered by LDC: a wait for the spread by object ids is not added yet (it asks every host; added only if one besides Ath needs it); "is this writer finished" is not added; "a member came into reach" is Dannan's `Nodes::watch` (`joined`, `left`, `changed`; a break shorter than `dead_after` is not told, and `joined` says nothing of any space). "Back and caught up" is ours: `Heads::watch_caught_up`, served since contract 5, told only when it changes. Checking it showed that the agreed `arrived`, `not_behind`, `holders_reached` and `may_decide` were missing from the header: added (`SpaceStanding`, `SpaceStandings`, `VersionedRead::standing`), feature/cluster-contract, not compiled; none of the four is built, and the other read answers are still to carry them. The changed calls go to the hosts from LDC's own text, Ilmarinen now, the others when they resume.
Known and to be made true by steps 9 to 11: a call through a space opened before a former member's rebind fails `other_founding`; versions kept out of a space are in no head
(`VersionedRead::set_aside`), so what the heads hold is the same on every node at one head; a write out of the clock's bound is never kept as written.

**Step 7, in hand: the tree layer** (branch feature/space-references, build/wt-spacerefs, off feature/cluster-merges `afd03cd44`; the
tree, census and register reachability files are the same on every branch). `caf531b28`: the contract's fields and three red tests
(`HeadsTreeControl.*`); `70809de7a` is the code. Neither is compiled or run: `run7a.sh` with `red7a.tar` and `green7a.tar` is on
build-host-3, to start when `run45b.exit` is there (red 3 of 3, then green with every suite that reads a tree). The design is in the
headers: `control` last in `TreeReferences` and `TreeRecordShape`, `TreeNodeChild::named`, the census counting both. A codec whose two
answers differ on CONTROL is refused by `Tree::encode_record`, naming the key; a difference in DATA is not, as hosts may have one.
Collection in bounded pieces, continuously, is a property of step 7 with its own forced tests (test 12 of the design).
**GO, 2026-12-27 (the maintainer through LDC, about 02:05Z): "Use the new design" and "Accept, shown to operator".** The collection rule may be written, in the landing order, every test red first:
(1) the renewals (A1 to A3, B1); (2) claims that name their space, the holder's question, the put's claim (layout v20); (3) the rule (C, E, F), and in that same change the two-list compare
of `2c37103b4`/`075985042` and the node-wide stop go. `run7h.sh` tests the replaced rule and is not run. Nothing is compiled before runbound's result.
The design, draft 1 and draft 2 with the conditions, is `2026-12-27-collection-rule.md`; it replaces the two-list rule, which frees nothing when a head moves in every pass.
**The replaced two-list rule, on feature/space-references, reworked at stage 3 with test 12. It is written: red `2c37103b4`, code `075985042`, neither compiled nor run. Its run is
`run7h.sh` on build-host-3 (after `run7g`; its trees are there: red7h, broken7ha to c, green7h), expected 13 of 13 red; broken-a 4, broken-b 3, broken-c 2 failed; green and its suites pass but for the lone-genesis case.
Test 12 waits for the design.** What the code does today (that branch's lines):
- `Node::maintenance_loop` (`node.cpp:1725`): after a pass `next_gc` is `interval` on if it has not settled, else `gc_interval` (5 min). "Settled" (`gc_pass_locked`,
  `:1199`) looks at the DATA sweep alone, so CONTROL work left over waits the whole rest (case a). Only a rebuilt inventory pulls `next_gc` in (`:1773`); a hold dropped, a window
  that has run, a member's answer or a claim released do not. A sweep that put something off is run again every interval until its grace has run (case e: it polls).
- `Collector::control_gc_step` (`ledger/collector.cpp:336-426`) says only how many it removed: not whether it ended its walk, nor when the next object comes due. Packs are compacted
  only when the walk ends in a call that also removed something (`:424`), one pack for that round. A walk that breaks on a newer generation has already moved its cursor past the object.
- `UnreferencedSince` keeps when each object was first seen, on disk, so it can say the earliest due time; both sweeps' cursors are in memory only (case f: a restart walks from the beginning).
- `MaintenanceGates` holds a sweep back for a quiet window after any event or generation move, ten windows at most.
Read for test 12 (2026-12-27): `Node::maintenance_loop` also calls `inventory_step` on every repair turn (`node.cpp:1765`), so a rebuild there leaves GC an inventory already built; its comment "Never swept in the
pass that built it" (`:1771`) is to be reworded with test 12. `UnreferencedSince::matured` is the only way in: it needs a call for the earliest sighting to mature. A sighting an unfinished walk has not renewed is
dropped by `pass_complete`, so a place kept over a restart must keep the renewed marks with it (`renewed` is true on load today, which only keeps one for longer).
**Test 12's design, settled 2026-12-27 (nothing written yet):**
- One pure class, `CollectionSchedule` (beside `maintenance_gates.h`, owned by the maintenance thread, given times, no thread or clock of its own), says when the next piece runs: `wanted(now)` on an
  event, `put_seen(now)`, `ran(outcome)`, `next()` = a time or none. The loop asks it instead of `next_gc`; the five minute rest between rounds goes.
- A ROUND is one walk of both stores (DATA and CONTROL) begun after the event that wanted it. An event during a round wants one more after it, never a restart of this one. A PIECE is one collector pass within the
  budgets it has (64 DATA, 32 CONTROL, 64 releases, 64 prunes). While a round is unfinished, or a release or prune filled its budget, the next piece is due at once: beside a user when the share has earned it
  (`_background.wait()`, not the next one second turn), idle straight away.
- After a round: due at the earliest of the first sighting to mature, the first retirement to pass its grace, the time a member that did not answer is asked again (`retry_window`), and the quiet window's end; with none of them,
  never, until an event. A refusal for the object's own age (`remove_if_older_than`, put again since) is a time too: the store must say when, today it says only no.
- Events that want a round at once: `metadata`, `membership`, `claims`, a move of a space's committed generation, and a hold dropped (NEW: `Holds` has no call for it). A `storage` event is only ever bytes landing
  (every use read in `distributed_store.cpp` and `storage_server.cpp`), so it makes nothing collectable; it wants a round within `gc_interval`, not moved by later ones, so an orphaned put gets its sighting and
  steady writes cost one walk per `gc_interval`, not one per write. That is the one use `gc_interval` keeps.
- An inventory that cannot be answered or is incomplete is tried again after `interval`, as now.
- CONTROL's compaction leaves the end of `control_gc_step` (`collector.cpp:455`) and becomes a piece of its own, one pack a piece, due while the packs have something to give back.
- Case f: the two cursors and the renewed marks are kept beside the sightings (a new schema of that file; the old one still read), and a round after a start goes on from the place and ends where it came in.
- Read since (2026-12-27): `compact_packs` rewrites one pack a call, the one with the most dead bytes, so a piece is one call. `LocalStore::untouched_for(id)` already gives an object's age, so "too young" can carry its
  due time with no new store call. A walk's place is the last packed id, then a directory iterator over the loose files: the packed place can be kept over a restart as it is; the loose one needs the last directory (xx/yy)
  kept instead, since an iterator cannot be. `Holds::drop` tells nobody: it gets a callback from its owner, called after its mutex is let go and only when an id's last hold went. The claims event is raised by the spaces' `StoreClaimBarrier`.
- Still to read: `next_object`'s loose walk, `StoragePool::next_physical`, when the barrier raises the claims event (added, released, or both), and the automatic-loop tests (`node_maintenance_test.cpp` main 2378 to 2505,
  `node_local_maintenance_test.cpp:367`).
Earlier shape, which the above fills in: each sweep's step reports `more` (its walk or its compaction has work now) and `due_at` (the earliest sighting to mature); the loop runs the next piece at once while there is `more`
(giving way between pieces, by the turns and the share it has), at `due_at` otherwise, and not at all with neither, until an event. The compaction is a piece of its own, one pack a piece.
The walks' places are kept beside the sightings. The ruling goes into the same step: the pass that built an inventory may remove what the one before it also lacked.
**"Two lists agree", as designed:** `InventoryStep` gains `previous`, the complete inventory published before the one this pass built (none after a start, or where it
was incomplete). `control_gate` and `data_gate` refuse a rebuilding pass only when there is no `previous`, and the tombstone gate the same. In a rebuilding pass the sweeps' `live` is
the union of the two, so an object either names is kept and its sighting starts later. "No head has moved": the gate's generation check, and `known_generation` before each delete, which
DATA already asks with the object marked and CONTROL asks just before the epoch (never inside it: the owner may hold its own lock there). The claims are asked again under the mark, as now.
Tests, in `ledger_collector_test.cpp`: red on today's code, an object both lists lack, past its grace, goes in the pass that built the second, one for DATA and one for CONTROL, with
`NodeMaintenance.WithACommitBeforeEveryPass...` beside them. The three races keep the object, so they pass on today's code by nature: they are proven red one guard at a time, each on
its own broken tree, since opening the gate alone leaves the other guards standing: broken-a compares with one list only, broken-b asks no known generation before a delete (sweeps and tombstones),
broken-c asks the claims once, not again under the mark. Seams: the public steps (a claim added between `inventory_step` and `control_step`), and
`held_here`, asked before the generation check, for the head that moves. **Tombstones too (LDC, 2026-12-26 23:56Z, under the same ruling):** a tombstone goes only if both lists hold it as past its grace and nothing has moved since the build; a
forced race beside it, red first: "a late write of the tombstoned key arrives between the two lists, and the key must not come back to life". At the collector that is: a retirement goes in a rebuilding
pass only if both lists hold the same one (id, stamp and token) past its grace, or both call it stale; a batch only if both hold it matured; nothing at all if `known_generation` has passed the build.
Stamping an unstamped one takes nothing away, so it is done. Whether the key itself stays dead is the owner's merge: for register spaces that is step 6's delete rule, so step 6 carries the same race.
**Read for it, and settled (2026-12-26 23:55Z; work in build/wt-spacerefs):**
- `PassFacts` gains one flag (a complete earlier inventory to compare with), false by default, so `contract_gates_test.cpp`'s tables over every input stand; new gate cases go beside them.
- `Collector::inventory_step` takes the ledger's inventory as `previous` before it publishes, only if complete. The union is an `IdLookup` over both; both handles live in the `InventoryStep`. DATA's
  protected ids take the unmatured retirements of both. The previous stays readable: a published snapshot is never changed while held.
- `Node::gc_pass_locked` (node.cpp 1167-1200): a rebuilding pass that swept must count as a sweep. `_gates->rebuilt_inventory` then `_gates->swept()` run in that order, and "settled" now requires a pass
  that built nothing. Read `maintenance_gates.h` first.
- Red cases in `ledger_collector_test.cpp`, over a `GcBed` whose every pass comes after a commit (generation, known generation and CONTROL epoch each one on, steady and wall time stepped): DATA and CONTROL
  each go in the third pass, past the grace. The second pass only sees them (`data_seen` holds 1).
- The races, each for both classes: (1) the second list names the object: kept, its wait begun again; and only the first names it: kept, no sighting taken in that pass; (2) a hook in `held_here` moves
  `provider.known` on: kept, and gone in the next pass once the list has caught up; (3) the hook retains a claim at the first question: the second, under the mark, finds it.
- Macha's trace files are never edited (`SOURCE.txt`: "a difference is a finding"): the ruling's differences are stated in `maintenance_steps_test.cpp`'s comparison, line by line, and named to LDC.
- **A changed expectation, by the maintainer's ruling:** Macha's recorded traces (`dagda/test/data/maintenance-traces/*.txt`) hold `control-gate-in-rebuilding-pass shut` for every rebuild; those with a
  complete list before them may open. Read who compares them (`maintenance_steps_test.cpp` or beside it), change only the lines the ruling reaches, name each in the commit and tell LDC.
- Comments that say "never used destructively in the pass that built it" to reword: `contract/reachability.h:85`, `contract/horizon.h`, `contract/gates.h`, `ledger/collector.{h,cpp}`, `node.cpp`, L17 in
  the requirements.
**Step 7, holds: a commit's tree and the node's own sweeps written, not compiled or run** (feature/space-references, local; decision
below, "How a hold is made"). Red `d21dba6af`, code `6b11363de`: `ledger/holds.{h,cpp}`, `CollectorOptions::held_here`, `for_commit`'s hold;
five cases: `LedgerHolds.*` (2), `LedgerCollector.AHeldDataObject...` and `AHeldControlObject...`, `HeadsControlNodeStore.ACommitHoldsEachNode...`.
Red `44f6380ac`, code `b93d600db`: `Node::holds()`, the spaces' `HeldNodes` (a merge's nodes too, as it uses the same store); two cases:
`NodeDeclaredSpaces.WhatARunningOperationHolds...` and `ACommitHoldsItsTree...`.
Red `7a58934ae`, code `42e5d22bf`: a commit or merge whose own node is gone once claimed is made again (`TreeNodeStore::lost`, `NodeGone`);
two cases: `HeadsReconcile.ACommitWhoseOwnNodeIsGone...` and `AMergeWhoseOwnNodeIsGone...`. All nine must fail in their red trees.
Decided: only the nodes the commit put are asked after, never all it claims, as a head put back to an old root may name nodes another
member holds; a merge is made up to three times before the other head is set aside, so a lost node holds up no read.
Red `6d551be71`, code `9a08d6112`: the head a hold was opened on (7); two cases, `NodeDeclaredSpaces.WhatAHeldHeadNamesStays...` and
`AReplacedHeadIsNotHeld`. All eleven must fail in their red trees. As written:
`Space::hold(view)` pins that view and is empty where its head stands no longer ("read again"), checked after the pin is made. The
provider reads the pins after the heads and adds what each pinned head names, in `inventory()` and `release()`. A pin leaves the space's
clock alone, so a long reader keeps what it reads and stops no other release; only a pinned head that is undeclared or holds a value that
cannot say all clocks its authors at zero. A pin enters the stamp and the release digest only once its head stands no longer: opening one
never shuts the collector's gates, and dropping one lets what it kept go in a quiet space. Its cases: replaced under a hold both kinds stay while another key's object goes; dropped, they go; a hold on a replaced view is refused.
**Next, in this order:** (a) what a merge brings that it did not put (11e): written, not compiled. `6e13ceadf` is the red test
(`NodeDeclaredSpaces.WhatAMergeBringsStaysThoughItsHeadIsReplacedMeanwhile`), `19f927ba5` the code: `Exchange::reconcile` holds both heads
until the merge is published or given up, and a sweep reads heads and holds as one (`Space::kept`; no forced test, a race with no seam).
Twelve red cases, in `run7e.sh`, made and on build-host-3 with its six trees (checksums match). A commit needs no hold on its parent: the replica refuses one whose parent no longer stands
(`parent_passed`). (b) a commit's hold until it can no longer land (8, 11d): written, not
compiled. `dcf076779` is the red commit (two cases, `NodeDeclaredSpaces.WhatAWriterHoldsIsThereForItsCommit` and
`ACommitPastItsDeadlineKeepsItsCallersHold`), `9834429f2` the hold's own adds (the first case passes, the second still fails), `468e631be`
the commit's share. As written:
- `heads::OperationHold` (`heads/operation_hold.h`) joins the `HeadHold` of the head it was opened on with a `ledger::Hold` for what is
  added. `Context::Heads::hold(space, view)` opens one, or says why not ("read again"); it is the last argument of `mutate`/`mutate_delta`.
- The job on the spaces' thread keeps a share, so it ends when the commit landed or can no longer land; a job never begun drops it.
- `Node`'s `Holds` is shared, so a host's hold may end after the node; adding to one after the stop is not allowed, and is documented so.
- The late case drives the collector alone: a whole pass truncates histories, which waits for the commit it stops half way.
- `ae7ce835f` moved `HeldHeads`/`HeadHold` out of `SpaceView`, where they could not compile; run7e's trees were mended and resent.
- Put again after the replacement with no hold: `06f053aeb`, `WhatIsPutAgainWaitsTheWholeGraceFromThen`, loose and packed. It passes by nature
  (`put_impl` renews both ages) and is in green7f only. The node the put did not reach belongs to (c): every copy a write counts is a put at
  its node, which renews it (read), and the other node's own 30 days hold. Only the shorter wait could take its copy early.

Then (c), the sooner window: **the put again time, the removal and the question are written, not compiled; the node cases are next.**
- *Which objects:* CONTROL whose claims were released here, unreferenced for the retry window and not yet for the grace, and not put again since.
- *Put again since* cannot be told from a copy's age: a repair push renews that too. **Written, not compiled or run** (feature/space-references,
  local): red `ea9758fcd` (three cases, `LedgerRetention.WhenAKnownObjectWasPutAgainOutlivesARestart`, `APutAgainIsKeptOnlyWithTheRecordOfAClaim`,
  `APutAgainsBytes`), code `7f755a893`; red `765e41125` (`Context.OnlyTheHostsOwnPutOfAKnownControlObjectIsRecorded`), code `9c03cde4e`.
  The claims record of an object keeps the TIME of the host's last put (`Claims::put_again_ms`, eight bytes after the clocks, log operation 4), and
  such an object waits the whole grace from it. Nothing clears it (changed from the first proposal, a flag the next claim clears: a late claim
  of an unrelated commit would have cleared it). Written before the bytes are renewed, so a removal beside it sees one or the other. A never claimed object
  gets no record, so is never due sooner. The one place a host stages CONTROL is `Context::Control::put`; a commit's own put again is followed by its claim.
  No run script yet: pack the two pairs with (c)'s next part. An older build refuses a log or record holding the time: one way, as the line is.
- *The question:* a new message pair, the ids in one batch, asked outside the epoch with a deadline, of everyone in "Who is asked before a sooner removal".
  A member answers with the members it counts and, for each id, that nothing there keeps it: no claim, no hold, no put again within the grace, and not named by its
  own inventory, which must be current and include its held heads. An inventory behind its heads is no answer.
- *The removal* is written in `Collector::control_gc_step`, red `5c7789f3c` (six cases in `ledger_collector_test.cpp`: expected red 5 of 6: `AControlObjectNotDueSoonerIsNeverAskedAbout` passes by nature), code `f2999436c`. Not compiled or run. An object past `retry_window` but not the grace,
  for which `CollectorOptions::control_sooner` answers yes, is a candidate; `control_unkept` is asked once a sweep, outside the epoch, and each id it gives back goes through the same
  removal as before (generation, epoch, claim stripe, `remove_if_older_than`) with `retry_window` in place of the grace. With either option unset nothing changes. A repair push that renews a copy's age only delays it by the window. A node deletes its own copy only.
- *The question to the members* is written: red `6cbda26a0`, code `1c50fb58c`, guide and changelog after it; not compiled or run. `store/unkept.h/.cpp` holds the member's half (`unkept_here`)
  and the asker's (`UnkeptSurvey`); `message::UnkeptAnswer` is the reply; `StorageServer::Stores::unkept` is what a node answers from, and `Node::ensure_collector_locked` sets
  `control_sooner` and `control_unkept`. Each call to a peer is bounded by `store.control_call` (30 s), one peer at a time, on the maintenance thread; a stop ends it. Expected red:
  `StoreUnkept.*` 9 ran, 8 failed (`ANodeAloneAsksNobody` passes by nature), `StoreMessages.AnUnkeptReplyIsItsMembersThenAByteAnId` 1 of 1; the node cases are written:
  eight `NodeDeclaredSpaces.Sooner*`. Their red run is the red commit's `store/unkept.cpp` under them: `...DoesNotAnswer`, `...AReadersHoldOnAnotherMember...` and `...PutAgainOnOneMember...`
  fail, 3 of 8; the other five pass by nature of a stub that lets all go. Test 11d is the put again and the holds of test 8. `upgrade.md`'s line goes in with the release's upgrade section.
- *Tests, red first:* all answered, it goes after the window; one member silent, kept; one names a member not asked, kept; never named, 30 days; put
  again on another member, kept on a node the put did not reach; test 7, a reader's hold on another member; 11 a to d; a reader past the window is told
  "gone, read again" (written: see "Resume here").

(d) the hold in the header's fourth revision. `9967b22e7` documents the hold (changelog, registers guide). `run7f.sh` and
its three trees are on the build machine, checksums matched; it refuses before `run7e.exit`: red7f 2 of 2 failed, part7f 1 of 2 failed, green7f all.
**Step 7, the declaration: written, not compiled or run** (same branch, local). `6bdde499e` is the red commit (the fields, the fixtures,
nine cases `HeadsDeclaration.*`), `0f27a03d8` the code: `HeadFields::values_say_references`, the option in `SpaceSpec`,
`TreeRecordShape::says_all`, `TreeShape::first_unsaid`, `Space::check_declaration` at every place a head is made or admitted.
`run7b.sh` with its two trees is on build-host-3 and refuses to start before `run7a.exit` (red 9 of 9, then green with the suites beside it).
Watch when it compiles: the constructor decodes the heads at open for spaces without `on_head` (cost tests), and whether the
reconcile's `std::logic_error` text reaches the caller of `converged()`.

**Step 7, in hand: the provider** (design settled 2026-12-26, "One provider, not two" and "The CONTROL epoch" in
`2026-12-13-space-reachability.md`). `9818d43d0` (feature/space-references, local) is the red commit: six cases
`NodeDeclaredSpaces.*` in the new `node_declared_spaces_test.cpp` (forced tests 1, 2, 4, 5 and the two-node one for a peer's author),
and `NeutralRef::control` in the tree fixture. Not compiled or run. The commit after it, "Answer for a declared space beside the register spaces, by
its tree" (`ddc9a3d73`), is the DATA half of the code. `ed7bca809` is the red test of the CONTROL guard and epoch
(`NodeDeclaredSpaces.ControlNoClaimWasReleasedForStays`, so seven cases now) and `3486e248d` their code. None of it is compiled or run. The two-heads case passes by
nature in red. `what_a_tree_space_claimed_stays` (`node_maintenance_test.cpp` 1102) must stay green: it is the undeclared case.
How `register_reachability.{h,cpp}` is widened, from reading it and its callers:
- `Open` holds no map for a declared space. `open`, `stamp`, `registers_behind`, the count of open spaces and `by_claims`
  (`node.cpp` 914-922) count each space whose every usable head has `values_say_references`: the flag alone, no walk. Any other
  tree space stays in `listed_elsewhere`. Node-local spaces are not among `Spaces::exchanges()`: their own upkeep handles them.
- **The CONTROL guard and epoch: written.** With no owner, CONTROL is removed only where a claim was released here, as DATA is. The
  guard needs a third tree in `run7c.sh`: `3486e248d` without `control_sweepable`, where the new case must fail on `own` and `replaced`.
  Watch: register spaces have an epoch now too, so a test that expects none, or their released tree nodes kept, would change.
- `refer` for one: `collect_nodes`, then `node_children` of each node: DATA to `data`; child nodes and named CONTROL to `control`.
- The unsaid check walks every leaf: the provider's alone, its answer kept by head; a hit clocks that space's authors at zero.
`9d2d70ba6` turns round one expectation of `LedgerUnionReachability.TheSpacesAloneGoStraightThrough`: it held that the spaces' epoch is
hidden where there is no owner, which the design now says goes through.
**Forced test 6, and what a head names beside its tree, are written with their code** (`e2d0ae3f0` to `1eef5fd66`, not compiled). A
merge brings a value from a side made before the declaration: nothing goes until it is rewritten, and Status names it in
`dagda.gc.values_unsaid`. `HeadFields::named_data`/`named_control` are kept while a declared head names them; an owner that leaves one
out has it collected, and nothing refuses that yet: see whether the mutation can check `Introduced::control` against them cheaply.
Two faults of the test fixture were found by reading and mended (`a7d9c4552`): the neutral owner claimed a value's CONTROL
reference as DATA, and its delta lost the reference's kind.
**`run7c.sh` with its `red7c`, `part7c`, `broken7c` and `green7c` trees is on build-host-3**, not started; it refuses before `run7b.exit`.
Expected: red7c 10 ran, 9 failed; part7c (no guard) 1 of 1 failed on `own` and the undeclared space's nodes, not on `dropped`;
broken7c 2 of 2 failed; green7c 9 of the 10 named pass, `WhatAPeerReplacedGoesHereToo` waiting on the members' answer, the
suites beside it green. `build/scratch/t7c` holds the trees unpacked (green3, red3, part3, broken3).
**The members' answer: written, not compiled or run.** Red `efd193439`, code `f52759724`, both local (feature/space-references). The pair
`get_authors`/`authors_reply`; `Exchange::peer_authors`; `RegisterReachability::ask_authors`, which `prove` calls for a space with no map.
A space with an author still unknown asks once in each inventory and once in each release head. `run7d.sh` with `red7d.tar` and
`green7d.tar` is on build-host-3, checksums match; it refuses before `run7c.exit`. Expected: red7d 5 ran, 4 failed
(`AnAuthorAnsweredForAsANodesIdFreesNothing` passes by nature); green7d all pass, the 13 of `NodeDeclaredSpaces` among them.
registers.md, upgrade.md and the CHANGELOG say it.
After it: holds, the sooner window, test 12 (the compaction mend inside it).

**Answered to Dannan (20:46Z):** step 7 needs neither the served list nor the founding that keeps older nodes out, and no code here
uses (g5) (see Decisions).

**The pushes: open since 20:41Z, not made.** Every branch and tag to both remotes, unforced; the six branches whose TODO text names
machines go as they are (the maintainer, through LDC). feature/first-commit-bound goes as
`feature/first-commit-bound-local-20261226`. Then `ls-remote` on both, and CLEAR.
They need the maintainer's approval in Dagda's own console; LDC knows, and that no other session is to make them.

**Answered (Ilmarinen and LDC, 2026-12-26), read from 0.7.0, nothing run.** With no reachability provider registered nothing
removes or compacts CONTROL, so the forge's 4 GiB stays until step 7 or a sooner route. With LDC for the maintainer: wait for
step 7 (recommended), or an offline tool first (all nodes stopped, one keep list, claims and held entries dropped with the
objects, old packs kept aside; what heads need kept is not yet read in full). Nothing is removed on a live node before the
maintainer chooses. **Our own fault, for step 7, test red first:** CONTROL is compacted one pack per collection round that
removed something (`ledger/collector.cpp`, end of `control_gc_step`), and the maintenance compaction covers DATA only, so
space stalls after a big removal: compact CONTROL as a maintenance stage until no dead bytes are left.

**(e) so far (`feature/class-placement`, `97452f453`, local):** the pure class rule and its six cases, red 6 of 6
failed, green 6 of 6 passed on build-host-4 (20:42Z); `ledger_availability_test.cpp` compiles. Its store part is not written.

**In progress.**
- **Step 3, write level and evidence: DONE at `432a5fc95`** (`feature/write-level`, `build/wt-writelevel`), 77 of 77
  named cases; the record is in `COMPLETED.md`. The whole suite is not run on it; it runs once with the merge list.
- **Steps 4, 5a and 5b: ended 21:31Z, one case red on the green tree; mended, waiting for cores** (state 21:34Z). red45: 32 ran, 13
  failed; red5b: 31 ran, 16 failed; both as expected. green5b: 52 ran, 51 passed. The failure,
  `LedgerHeldLedger.ARecordRebuiltFromTheDiskIsOfUnknownClassOnceAnyWasNamed`, was the code's: a ledger seeded a second time took
  classed objects for ones of their stored kind. The store seeds a ledger once, so no node could meet it. Mended as
  `a93d88a6c` (feature/object-classes), `46d44ddd8` (class-placement), `33ff3efee` (space-references), local, not compiled; every
  prepared tree on build-host-3 carries it. Next: `run45b.sh` (the 52, then the whole suite once; `run45b.exit`; logs `green5b2-*`), queued
  for 2 cores with one background wait, then `run7a.sh` (now after `run45b.exit`), `run7b.sh`, `run7c.sh`, `run7d.sh`, `run5cd.sh`,
  each under its own claim. When green: carry the base forward, tell LDC and Ath, record here, remove build/wt-red45.
- **Step 2, the one base: pushed, its whole suite not run again since the mends.** `feature/cluster-base` `8b4922e1f`
  (`89d6768a1` and one line of docs), origin and forge. The record is in `COMPLETED.md`. What is left of it is the merge list below.
- **The merge list: `feature/cluster-merges` `4ab5813ae`** (origin; build/wt-merges): own-reads, claim-stripes,
  background-share, space-founding, the base, step 3, and since 19:26Z steps 4 and 5a, and now 5b (`feature/object-classes`). Its first
  build (`391a72f88`, 19:10Z) stopped at one file: `test/fixtures/agree_nodes.h` was written for an older Dannan's
  `Agreement::Call` and `Schedule`. Mended to the shape of Dannan's own fixture (`39b1ac3f2`); no case changed. No
  suite has run on it.
- `feature/cluster-contract` `f92566307` (origin and forge): the base plus the header's third revision (`d243b9022`).
  Not built against Dannan's contract 2, whose headers are on Dannan's develop since 19:50Z (its suite 3282 of 3282 on the branch).
- `build/wt-read-0.5.0` and `build/wt-read-0.6.1` are detached worktrees of the two tags, for reading; remove at the end
  of the found-over work.

**Next, in order.**
1. The pushes and the CLEAR, as above.
2. The merge list's run (above): counts against 1827 plus the merged branches' cases, the base carried forward to it; tell
   LDC, and Ath through LDC how a host learns of each own-reads exception.
3. Code for the header's late data and entry versions comes with step 9 and step 6.
4. **Step 4, the read's four answers: written, NOT YET COMPILED.** `build/wt-readanswers`, branch
   `feature/read-answers` (on origin) off `feature/write-level` (`432a5fc95`). `5c5505b76` is the red commit: eight new
   tests in `context_classed_objects_test.cpp` (21 cases in all) and `Members` giving identities, not a count. Its
   tip is the code. Merged into the merge list.
   - *To run:* with the merge list, above. The read and ensure-local cases and `StoreRepair.TheServerRefusesInMachasCodes`
     run in its whole suite.
   - *What it does.* `ReadOptions::settle_absence` (set by the classed calls, off for others): found nowhere, the read asks
     every node a second time in the same deadline. `ReadResult` and `DataLocal` gain `absent` (who said in every
     round that it holds no copy), `claimed` and `settled` (two rounds asked). A reader that joined a fetch in flight
     asks afresh, since that fetch's answers may be older than the read.
   - *This node* says so only with every disk online before and after. A peer's 404 says `not_found_claimed` in its code when
     it holds a claim; the status is unchanged. A node before this change never says it, so in a mixed cluster
     a claim held only there reads as `none`.
   - *The judgement* is `judge_absence` in `classed_objects.cpp`: the members of all the domain's classes and this node, as
     they stand when the answer comes, less `absent`. Any left: `copies_unreachable`, naming them. No time
     for the second round and none left: `copies_unreachable`, naming all. Else `named_and_gone` or `none`.
   - *Not in this step:* `handover` (step 9), the event for `named_and_gone`, and a read made through a register's reference.
5. **Step 5, object classes served: 5a, the held ledger's classes, written, NOT YET COMPILED; the rest is the design below.**
   - *Found (2026-12-26, read in the code).* The classed write already takes a class's `copies` and `spread`, but only for
     that write. Placement, repair, owed copies and capacity all use the one `DistributedStoreOptions::replication`
     (`distributed_store.cpp`: `ranked`, `write_placement`, `replication_set`, `should_own`, `logical_capacity`, and
     repair's `settled_by_holdings` and `push_some`), and one advert, `extents_advert`. So an object of a class with another
     count is brought to the store's count by the first repair pass. No holder records an object's class, and neither the
     loose nor the pack record has a spare field (`local_format.h`).
   - *Checked (2026-12-26, in the code).* Repair removes a surplus copy in one place, `DistributedStore::finish_push`: enough
     keepers, this node not one of them, no claim here. The held ledger (`ledger/held_ledger.h`) is a trie of the DATA
     objects a node holds, whose value is always 1: it is synced with the put, loses the object with its removal, and
     its value already travels (`trie_diff.h`: a `TrieDifference` is also an id both hold with other values).
   - *Proposed: the class is the held ledger's value* (it replaces an earlier idea, a sealed journal of marks: that needs
     its own sync for each small object, keeps every id in memory, and a cut at a damaged frame loses marks unseen).
     (a) Value 1 is "the class of its stored kind", as every object now has; another value names the class or classes
     it was written under; a third is "class unknown". (b) The ledger is rebuilt from the disk when lost, and the disk does
     not know classes, so a durable marker beside `seeded` is written before the first classed record: with it, a
     rebuilt or re-found object is recorded unknown; without it, 1. (c) The puts and fetch replies carry the classes after
     the principal. (d) A diff where both sides hold the object with other values is not a missing copy: the holders take
     the union, and a known class replaces unknown. (e) Placement, repair, owed copies and capacity ask for the count
     and capability of the object. Two classes: the greater count. (f) Unknown class, or a class the domain has not:
     copied as wanted, never removed (`finish_push` refuses the drop).
   - *Checked since:* the survey (`ledger/availability.cpp:72-79`) counts only an id that one side lacks, so other values are
     never read as a missing copy; it does nothing yet for an id both hold with other values, which is where (d) goes.
   - *5a, written* (`feature/object-classes` `92c58e937`, build/wt-classes; red `351af44d4`, 7 new cases, 11 in the file):
     `HeldClasses {unknown, stored_kind, names}`; `HeldLedger::record_written`, `learn`, `classes`; the marker file `classed`,
     durable before the first record that names a class. A name is at most 255 bytes, a record at most 32
     names (more: also unknown). A record that cannot be read is unknown. A store that names no class writes what it
     always has. Nothing calls the new three yet.
   - *Still to check:* every place `local_store.cpp` records in the ledger (the main checkout's lines 182, 436, 860, 919,
     1150, 1197, 1232, 1261, 1937, 1952, 2050: which are writes and which finds); CONTROL objects, whether their store has
     a held ledger of its own (`open_control_store` gives it `ledger/control`); a trie journal cut at damage (`before_cut`)
     loses records, found again as unknown only once the marker is there; what a host's `replication` means once
     classes are given; that Dagda 0.5.0 opens a state with the marker and other values (the revert rule).
   - *5b, the local store and the pool: written, never compiled* (feature/object-classes: red `78a305e19`, `216055fa2`;
     green `8af7dac31`; in the prepared run). What it does:
     - `ledger::PutClasses`, a last parameter of the five puts of `LocalStore` and `StoragePool`: nothing said (the
       default, today's `record`), `written(name)`, or `copied(HeldClasses)` for a copy a holder sent. `classes(id)` on
       both; the pool's is the union over its backends, known replacing unknown.
     - `HeldLedger::record_put(id, classes, anew)`. With no record a copy is of exactly the classes given; with one they
       are learnt. A put of a held object that adds nothing writes nothing (found at the install, so nothing races it).
     - A corrupt loose file stored again is not recorded as removed unless the put fails, so its classes stand.
     - A name too long throws before a backend sees it; else the pool would have taken that backend offline.
     - Two faults of 5a mended: the seed keeps the changes of an object whose class was said (its snapshot does not say
       it); and `classed` is made durable by a put's flush before the seed ends, so a walk begun again after a crash
       finds unknown, not the stored kind's class. What a first, uninterrupted walk finds is of its stored kind's class.
   - *5c, the wire: the codec is written, tests first (`4995c1482` red, 3 cases; `fabf1b15a`), not compiled and not in the
     prepared run; the server and the store are next.* Decided:
     - An object of its stored kind's class alone says nothing: its payload stays byte for byte, so a cluster that names no
       class is unchanged. Otherwise, after the principal: byte 0xff, flags (1 unknown, 2 stored kind, 4 said by a
       holder), count, names in order. In a fetch of many: answer 4, `sent_classed`, the same after the bytes.
     - An older node refuses such a payload, rightly for a put: it could not keep the class. An older reader cannot
       read one either; found-over is every node or none, so no cluster stays mixed.
     - A put that says nothing is `written("")` at the receiver, never "nothing said": an unclassed write of an object
       held under a class makes it of both. A fetch reply that says nothing is `copied` of the stored kind's.
     - The holder is asked its classes just before it reads the bytes, by one new call, `StoragePool::copy_classes(id)`
       (written, not compiled: red `a2448d289`, green `5d7c6a6d1`; it answers a `PutClasses`): `copied(classes(id))` when that says; when it does not (no ledger, not
       seeded, no record yet), `copied` of unknown class if any online backend's ledger ever named a class
       (`HeldLedger::_classed`, which needs an accessor there and on `LocalStore`), else `copied` of the stored
       kind's, or a first walk would spread "unknown" over a cluster that never used classes. The server and the
       store's senders both use it.
     - Red first, in this order: `copy_classes` in `store_storage_pool_test.cpp` (a classed object, an unclassed one, both
       before the seed); then the server (a put says its classes and they are kept, a silent put is `written("")`,
       `get_object` and `get_objects` say them); then the store. No test drives `StorageServer` by itself; the
       nearest are the cluster fixtures in `store_distributed_store_test.cpp`.
     - Then the store: `WriteOptions` gains the class (`classed_objects.cpp` `write` sets it, the default class's name
       too); the launch in `write`, `put_on`, the offered push, `LocalCopy`, the fetch's result and repair's
       `put_in_place` carry classes; the server's `handle_put`, `get_object` and `get_objects`. The cache keeps none.
     - A classed write records the class it resolved to by its name, the domain's first class too. "The stored kind's" means
       only an unclassed write, whose class is the one `ClassOfKind` gives at a founding: in a domain whose first class
       is not that one, the two would differ.
   - *5c, the server: written, tests first, not compiled* (feature/object-classes: red `ac1e34682`, two cases,
     `StoreRepair.TheServerKeepsAndSaysAnObjectsClasses` and `.ClassesCountTowardsAFetchsExtent`; green `d750af8e7`; origin). What a
     fetch of many says of classes counts towards its extent.
   - *5c, the store: written (`377e64ef0`, feature/object-classes, origin), not run.* The merged tree with feature/cluster-merges is
     clean (`244d8e6c5`); its 13 changed files are being compiled on build-host-4 (claim `objects5c`, 1 core; `/root/dagda-5c`, ends with `obj.exit`).
     - A read does not ask for classes, being user access; whoever passes a copy on asks then, by `DistributedStore::said_or_known`.
     - The cache: `PersistentBlockCache::put(id, data, classed)` makes its `classed` file first; `names_classes()` is never unset in a
       process, since bytes read from the cache open before may still be on their way to the store.
     - To run, on build-host-3's tree after `run45`: red one `feceeb993` (4 cases: three of `StoreMessages`, `StoreStoragePool.ACopySentSaysItsClasses`),
       red two `8f7f72a9f` (8: two of the server, six of the store), green `244d8e6c5` (those 12, two of `StorePersistentCache`, then the whole
       of those five suites). These are tree ids in this repository; `build/scratch/red5c.sh` makes the red ones again.
     - One rule for every copy whose classes nobody said, a promotion included: what the ledgers record of it; else unknown if the cache
       is `classed`; else `copy_classes(id)`.
     - Red tests written, not compiled or run (`23b584c2a`, origin): `ContextClassedObjects.AWriteRecordsItsClassAtEveryCopy`,
       `.ACopyBroughtToAMemberThatWasAwayKeepsItsClass`; `StoreRepair.CopiesRepairMakesKeepTheirClasses` (pull many, pull one, push),
       `.ACopyThatAReadOrTheRestorerBringsKeepsItsClasses`, `.APromptCopySaysEveryClassTheCopyHereIsHeldUnder`,
       `.ACopyPromotedFromTheCacheDoesNotLoseThatItHadAClass` (its part where no class was ever named passes by nature in red).
       `replicate_all` has no case: it is a host's unclassed write, not a holder's copy.
   - *5c compiled on build-host-4 (20:17Z):* all 13 changed objects, no error; claim released. The brace warnings are
     mended (`fb4a70046`); one is left, a `RepairLists` built without `unavailable`
     (`store_repair_test.cpp`, 4720 in the merged tree). Its red and green runs follow the build-host-3 run, in the same build directory.
   - *Then (d), written and compiled, not run* (build/wt-classes; `fb4a70046` is its red commit, its code the next):
     - Holders learn each other's classes from the survey's diff, in batches of 256 (`AvailabilityService` is handed
       `StoragePool::learn_classes`); one rule joins two records (`HeldLedger::join`: the lowest 32 names; unknown when
       both are, when a name was left out, or when either is unknown with 32 names). `TrieUnion` takes the join too, so a
       peer sees the classes of every disk. No capability is asked: found-over is every node or none.
     - Red cases: `LedgerHeldLedger.HoldersThatJoinTheirClassesAgree`, `.AClassLeftOutIsNotForgottenWhenAnotherHolderIsHeard`;
       `LedgerTrieUnion.JoinsWhatItsPartsSayOfOneObject`; `LedgerAvailability.TheSurveyLearnsWhatAPeerSaysOfClasses`;
       `StoreStoragePool.EveryDiskThatHoldsAnObjectLearnsItsClasses`; `StoreRepair.TheSurveyTeachesEachHolderTheOthersClasses`.
   - *The trees for the next run:* green `bb119a04c` (`feature/cluster-merges` `afd03cd44`, origin; the test's brace mend in it is not yet
     compiled); red three, (d)'s tests without its code, `d1c2726f9`. Before a merged tree is shipped: `git merge-tree`'s exit code and `git diff --check`.
   - *Then (e) and (f), placement and repair: begun on `feature/class-placement`* (off `afd03cd44`; origin; build/wt-placement). **Nothing of
     it is compiled.** Done: the survey keeps what each peer says of the classes of what this node lacks (`PeerDiff::classes`,
     `joined_classes`, `PeerHolds::classes_of`), and `count_copies` takes a count for each object: red `e96991a64` (2 cases,
     `LedgerAvailability.TheSurveySaysTheClassesOfWhatOnlyPeersHold`, `.AnObjectIsShortOfCopiesByItsOwnCount`), code `5eda9f585`.
     `AvailabilityService` still counts by the one `replication`. The rule below is `store/class_rule.h` (pure): red `68f7718aa` (6 cases, `StoreClassRule.*`), code `d1c847301`. Next: the store asks it. The shape:
     - The store is handed the domain's classes and which one the stored kind's is. One pure function answers what an object wants from
       its `HeldClasses`: a list of {copies, capability}, and whether a surplus copy may be dropped. **An object of two
       classes is held for each** (4g, 4.1): its owners are the union of each class's set. Classes needing the same
       capability are one entry with the greatest count, since a rank by count would else give more owners than either asks.
       Unknown, or a class the domain has not: the default count beside what is known, and never dropped.
       With no classes given it is `replication`, as today.
     - What a node is capable of comes from its record in the agreed list (4g 4.11), not from an advert; the store is handed a function
       for it, as `ContextClassedObjects` is handed `Members`. Until the list serves it, every storing node has none.
     - Everything that reads `_options.replication` for an object asks it: `ranked` (the rank order depends on the count, so every node
       must reach the same one), `write_placement`, `replication_set`, `should_own`, `logical_capacity`, `run_write`'s target (a class
       wanting more than `replication` is today not written past the set), and repair's `settled_by_holdings`, `push_some`, `holder_of`.
     - `finish_push` drops the copy here only when the object's classes are all known and the domain's.
     - A pull must know the class before it moves bytes: `should_own` is asked of an object not held here, whose classes no
       ledger here has. The survey's difference carries the holder's value (`survey_by_diff`, the branch for "held there, lacking
       here", drops it today): `PeerHolds` keeps it for objects not of the stored kind's class alone.
     - `count_copies` (`ledger/availability.cpp`) judges `below` by one count for all objects: it needs the object's own.
     - *Red tests written, `67b106c6c` (local, not compiled):* `StoreClassPlacement.*`, 7 cases in `store_class_placement_test.cpp`; the
       commit also declares `DistributedStoreOptions::classes`, `stored_kind_class` and `has_capability`, which nothing reads yet.
       `ACopyOfUnknownClassIsNeverDroppedAsSurplus` is expected red on its last line, the others on their count.
       *Store code, begun at `d2c7e79b4` (not compiled):* `_rule`, `classes_here`, `sets_of`, `in_order`, `ranked`/`should_own`/`replication_set` by class, `WritePlacement{owners, set_short, sets, stands_in}`, and `run_write`. With no class declared (`ClassRule::plain()`) nothing is looked up and every answer is as before.
       *How each remaining place is to go:* the ephemeral write's evidence and `finish_fetch` ask by the classes said, joined with those here; `settle_owed` reads the object first when it is not held here, for its classes, and is short when a set is; prompt replication's target is the live owners' number; a cached copy, whose classes nobody said, is not promoted where classes are declared; a claim looks for holders on every storing node, places only on those the classes allow, and seeks at most the owners' number for each object; `remove` works out the sets before it removes, as the record goes with the copy; `copies()` of an object not held here asks its holders' classes. All of that is written, `8ff6f75fe`, but for `copies()`.
       *Repair, `3e5b277c3` (not compiled):* `placed()` gives each set over the active nodes; a plan fills and counts each set by itself, a copy in one counting for the other; the drop of this node's surplus copy asks the classes recorded at that moment, so one learnt since the object was planned holds it. `logical_capacity` counts the copies and nodes of an object written with no class. `fetch_many_from` needed nothing: it stores what the holder said.
       *Decided here:* where classes are declared, a missing object no survey names a holder of is not fetched, as it may be of a class this node cannot hold; the survey that names one lists it again. Consequence: what only a member that cannot answer a survey holds waits for that member to answer, or to send it.
       *Counts, tests `b5146d386`, code `875293994` (not compiled):* the survey counts each object by its own classes (`AvailabilityOptions::copies_wanted`, set by the node only where classes are declared). `CopyCount::classes_known` is false where no copy here says the classes, and `wanted` is then an unclassed object's. A mend of `3e5b277c3`: with no class declared, a surplus copy whose classes were never recorded goes, as today; one of a named class stays. `heads/exchange` uses no copy count, so nothing is owed there.
       *The other paths, tests `71bbfa999` (not compiled):* one case each for the owed, prompt, claimed, read and removed copy of an object with a class, to be red on the code of `67b106c6c`.
       *(f) has nothing left to write:* an unknown class, or one the domain has not, is copied at the default count and never dropped as surplus; that is in the class rule and in
       `3e5b277c3`/`875293994`, with `ACopyOfUnknownClassIsNeverDroppedAsSurplus` and the unrecorded-surplus case. It is proven by (e)'s run.
       *Left in (e):* the run alone; `runplace.sh` is staged on build-host-3 (red at `67b106c6c`; the `copies()` case does not compile there, so its red is the code with that one line taken out; the unrecorded-surplus case is red at `3e5b277c3`). Later, with the wire change of contract 10: a holder's answer to `have_object` carrying the classes, so that `copies()` knows them from any node.
     - *Read for it, 2026-12-27, no code yet:* `run_write` already has the write's own `PutClasses`; an object held here may have more, so its set is asked
       of the two joined. Its order is `owners_of` the sets, then the fallbacks of each; `floor` is a majority of the owners (or the spread, at most them);
       `target` becomes the owners' number, not `replication`; a fallback stands in only for an owner of its own set, since one without the
       capability must never be sent a copy. `DistributedStoreOptions` gains the classes, the stored kind's name and the capability function.
   - *Tests, red first:* a class of one copy stays at one after repair; one of five reaches five; the mark lasts a restart;
     a node lacking the capability is never sent a copy; two classes of one capability, the greater count, and of two capabilities, each its own set; unknown class never removed;
     a pull asks before it moves bytes.
6. Steps 6 to 12, in this order: step 6; **step 7's declaration and CONTROL references** (LDC, 2026-12-26: before the
   administrators' adapter, whose takers are stood down while the forge is live; the maintainer: the forge's root fix
   goes "ahead of 0.2.0"); the adapter; the rest of step 7; then 8 to 12. Step 5 changes the contract for object classes: tell every host, Ilmarinen by name, and Macha.
   4g's entries 89 to 119 are read (2026-12-26). When the base is on a Dannan carrying `dannan/cluster/reason.h`, replace the
   look-alike `Refusal` and `Absence` by `using`.
   - **The declaration's shape is in that file, "The shape"** (2026-12-26, Dagda's; mended on Ilmarinen's answer the same day: `says_all`, the head alone holds the state, holds for readers and writers).
   - **Step 7 carries the head spaces' declaration** (`2026-12-13-space-reachability.md`): nothing of it is written on any
     branch. A hole in it (Ilmarinen, 2026-12-26; confirmed by reading): `TreeReferences`, `TreeRecordShape` and
     `TreeRecords::child_data` (`heads/tree.h:211-251`) say DATA ids only, so a value cannot say which CONTROL objects it
     names. They must before any space may declare: a CONTROL object named only by a value would be taken for
     unreferenced. Red first: a declared space's value names a CONTROL object, it survives the grace; the value stops
     naming it, it goes. The kind is said for inline, child-sequence and spilled references alike.
   - **0.7.0 has no way for a host to drop CONTROL objects** (read at the tag; told to LDC and Ilmarinen, 2026-12-26).
     `Objects::remove` is DATA only; the collector removes CONTROL only with a host's reachability provider, which does not
     have Dagda's own tree nodes added for it. Relief without a delete: a higher `NodeOptions::control.limit`, a live
     change, so the maintainer's yes. The forge has 12,570 dead index objects, 3.87 of 4.27 GB, on one node.
   - **Settled: superseded CONTROL objects go sooner than the 30-day grace** (the maintainer, 2026-12-26; Decisions). Tests, each
     red first: every member answered it holds no reference (or was retired), and one is unheard (kept); never named
     (kept 30 days); a reader on an older value past the window gets the named "gone, read again" and its retry succeeds.
     **Ilmarinen waits for it** (the maintainer chose step 7 over an offline tool, relayed by Ilmarinen, 2026-12-26): the live nodes need
     the CONTROL compaction and the objects replaced before the declaration gone too (the shape, "Replaced before the space was
     declared"; to prove in the code first: that the claims of 0.7.0's commits still stand and say which commit made them).
7. Docs owed with the 4f line: `docs/guide/registers.md` does not say that an empty space reads generation 1, nor how
   "founded and empty" differs from "not founded".
   Nor how a host tells a put refused by a removal (`conflict` set, `found->tombstone`) from a stale condition, and that
   a removal not yet received here is seen only after the merge, by a watch and `get_register` (told to LDC for
   AthenaSIP, 2026-12-26).
   The eight host questions on contract 10 are answered with the header's fourth revision (Resume here).
8. **Repair still to do** (Macha's ask, 2026-12-26; for 0.9.0, after the critical path; LDC has no objection).
   `RepairDiagnostics` has only counts since start, so slow repair looks like stuck repair. Wanted: objects and bytes
   still to send or fetch as the latest walk found them, less what landed since, with when that walk ended and whether a
   whole one has; what no peer can supply stays in `pull_unsourceable`. Tests first.
   **Added from Ilmarinen's questions (28 December, by reading):** (a) it must answer a node's readiness: what this node should hold and
   does not, and whether a whole walk has ended since the node joined, since 0 before that means "not looked yet". (b) `CopyCount::wanted` is the
   set that can be formed now (distributed_store.cpp:3220), so a lone node reads 1 of 1 where the store keeps 3: the count must show
   the configured copies too; red test first. (c) No batched `copies()`: one id a call, a worker held for each. A need of Ilmarinen's
   to come in its statement; not promised.
9. **"Opened with no store" is readable at any later start** (Kvasir's condition on 4g's entry 127, 2026-12-26). The mark
   is durable in Dannan's formation record; Dagda's part is to show it per space and per domain from a read, not only by
   the `set_reformed` notice. `context_v10.h` has it (`LossMark loss` on `DomainEntry` and `DomainSpaceOpened`), served with
   step 11. Dannan's shape is on its develop (`dannan/cluster/registers.h`,
   `dannan/cluster/reason.h`), its suite passed: `LossMark::made_with_no_store`, kept in the set's record until a newer
   mark replaces it, and `Evidence::loss` on a decided answer. **So the header's fourth revision can go on**; tell Dannan
   if it needs another shape (open until the plan's step 7).

**Open questions (none blocks the work in hand).** With the maintainer through LDC, not ruled: what "strict" means
for a read; that merged data needs no founding; that one place decides whether a node may vote. Carried from before
the stop: the law text; Ilmarinen's held-token question; `durable` after a clean stop.

**Who waits on what.**
- **ANSWERED TO DANNAN (2026-12-26, delivered at the third send); its reply is waited on.** (a) Its narrowing of
  118 holds if "no formation has opened the set since the new founding" is a decided record the opener reads, never
  silence, and if a set none of the named nodes holds is never opened empty silently (marked, so that the adopter's
  arrival is a hand-over the host is told of). (b) 115: `RegisterMap::get_register` gives stamp, writer, dot and the
  removal flag; the contract offered no opaque version and no comparison. Both are in the header's third revision:
  an opaque version on each merged read, a marker's included, and a comparison with three answers: covers, does not
  cover, cannot say (expired, marker dropped, restored copy; a claim is never given up on it). Keep-both spaces
  compare the dot against the head's clock, never the stamp; the version is a whole key's register's. (c) Macha's
  condition on 110 agreed: an old store answers nothing for the set's REGISTERS only.
- `UserStore` is on Dannan's develop at `0b4bde6e` (Dannan, 2026-12-27; its hosted CI had not ended): read the header there before the adapter, which comes after step 7.
- Dagda waits on Dannan: the 4.7 model
  (step 12 only) and its result for entry 92; `registers.h`'s final shape; whether Dannan at Macha's pin opens over a
  binding file. On LDC: Lugh's view of the UserStore
  adapter.
- Entry 110, ANSWERED to Dannan 2026-12-26 (LDC to be told): yes for a restored member, with three collisions. (1)
  Stores found whole and carried (4.8): their contents count as state in a close only where the opening has no
  deciding half without them, and a removal's record is not dropped between the decision that ends a seat and the end
  of the opening that replaces it. (2) An adopter answering a close under a new incarnation (4.9) gives evidence for
  the hand-over, never choosable state. (3) Founding over old stores (step 11): the founder's opening takes its
  state from its own stores; later joiners bring theirs as late data. Decided sets only.
- LDC and the hosts wait on Dagda: each piece as it lands (LDC, Mimir and Dannan told of the base and header, 18:30Z).
- Owed to peers from before the stop: replies to Mimir (large-object draft 3) and Hearth; fold-rule figures for LDC.
  Lugh's P8.3 run and Hearth's cut-off write are theirs to send.

Older working notes (to 26 December, the P0 and DurableStore entries among them): `2026-12-26-working-notes.md`.

## Later work, in order

- **DurableStore last sync time (Mimir's ask, 2026-12-24, accepted for 0.10.0, behind keep-both):** `DurableStore::Figures::last_sync_ms`, `std::optional<int64_t>`, Unix ms from the injected wall clock at each completed sync (an open that syncs counts), empty until one completes. Serves the maintainer's "Answer as Valkey" LASTSAVE ruling for Mimir; general as a figure. Red first; tell Mimir the commit when on develop.

Nothing here starts before 0.8.5 is tagged, unless "Resume here" names it.

**0. First: state that only grows (the maintainer, 2026-12-10).** "unbounded growth with a hard limit is just, stupid ... I
expect you to not make mistakes like this, identify them if you have, and fix them", and never make another project change
its code for a fault of ours. The case: a lease record is never dropped and the table holds 65,536 for the whole cluster
(`lease/lease_table.h:56`). The audit of 2026-11-29 (A2) had it and only proposed a higher limit: wrong, a higher limit
still fills. Lir is told not to design round it.
Steps: (a) a failing test of a full table, and of release then re-acquire never reusing an epoch; (b) the design and fix,
with no change to the lease calls; (c) the same two questions (what removes a record, what happens when it is full) asked of
everything Dagda stores or merges, each fault fixed here.
The audit is finished: `agree/`, `store/`, `node.cpp` and the rest bound one message, one value or the disk, or are swept.
`lease::EpochFence` is in memory and forgets the least recent name at its bound. Two faults, in this order:
1. **Lease records: urgent.** They grow with every name ever used. Proven on build-host-3 (2026-12-10, Release, Dannan 0.14.1; 6 of
   the 8 lease tests pass, the two new ones fail as designed): a released lease stays for good and comes back on a fold, and
   folding two tables each under the limit throws `too many claimed collection records`. Lugh's plan has a lease per user
   for TOTP (no code yet): the fix must serve names without end, with no change asked of Lugh. Only Ilmarinen and Manannan
   call leases today. **The coordinator's review of the design (2026-12-10):** the approach is accepted; the fold, the commit rules and the
tests may be written; the stored form is not merged until these are settled. (1) A node that is behind reuses an epoch.
**Answered, second form (2026-12-10):** the coordinator
refused a wall clock in the epoch (not exact, unbounded, past 2^53). An epoch with its holder names one grant exactly, with no
clock and no agreement, and the fence takes the holder; a fold marks a kept lease that the other side knows to have gone as
far, and its holder's next acquire goes past the mark. Epochs stay small, so no project's test changes. Written on the branch
with tests, syntax checked, not built. (2) Folds in different orders can end with
equal clocks and different leases, and a pair that compares clocks never meets: test it through the real exchange, and
show it settles without endless commits. (3) One change of stored form: the head clock's fix is designed, and sent,
before this form is fixed, with a version number (not a patch). (4) Show that a fold of several full sides fits the
message limit, or what happens when it does not. The two old-rule tests may be rewritten, reported by name.
**The epoch rule is accepted (the coordinator, 2026-12-10)**, with the mark's test to be seen failing with the mark taken
out. **Its three further points are settled (2026-12-10; the lease note, "A node that lost its store"):** (a) the fence takes the
grant's author in place of the holder, and a node takes a fresh author at its first commit in a space after every start, which
**adds an author for ever**, so it is
replaced below. The restore guide is to say that a virtual machine put back with its memory is not covered.
**`feature/clock-growth` ships with DurableStore**, the release after 0.8.4 (the coordinator: released code may not open its
store again, so it waits for no lease work). (b) and (c) are done in the guide and the header.
**The author design is accepted (the coordinator, 2026-12-10), in place of retirement and of a fresh author a start:**
`TODO/2026-12-10-authors.md` on `feature/lease-records`. One author a store, and a start (an ordinal and a random tag) drawn at its
first commit after it opens, so restarts add no clock entry; the clock is kept in pieces past 1,024 entries, so no count fails a
commit; the release walk replaces a live object's covered claims by one of the node's own; the fence is (epoch, author, tag).
Its conditions are in the note, and modelled exact (`build/author-model/`: `model.py`, `claims.py`, `steps.py`): an earlier start's last number
comes from the head held, never the number reserved. That a head is kept before a peer is sent it is checked in the code. The pure clock
(`dagda/heads/clock.{h,cpp}`) is written with its tests, and the fence takes (epoch, `GrantId`: author and start's tag) since 2026-12-11 (c2e4a491). Left for later: tests
through the real exchange of a wiped store and of a chain that cannot be fetched. It ships in the leases' change of stored form.
**Gaps found for Ath (2026-12-10):** no range erase on a tree; `Space::changed` works the whole difference out again each
page; a register space's collector pass walks its whole tree. Ath is told. The fourth, a delta past the 128 MiB message
limit lost to peers, was wrong and is withdrawn with Ath and the coordinator: a delta is kept only when smaller than the
full record (`heads/space.cpp:450`, `heads/exchange.cpp:1121`), which in a register space is the head alone. The lease space's
record holds all its entries and could pass it: bounded on `feature/lease-records` (below).
**For the maintainer's next round of questions, range erase (Ath's decision 41: a large erase is atomic):** one change
whatever its span, in the tree update and the delta, composing with upserts in one commit. The fold shows the caller's
merge the erase as a change, with its range and side; a key is otherwise judged on its own, as today. The commit and
delta cost log n and two edges; the fold and the collector still grow with the span, outside the commit, which Ath
accepts. Ath needs no special rule for a write beside a range erase: judged per key is right for it. Not promised until
answered; Ath builds on a fake meanwhile and deploys large truncates only on its release.
**Extent sizes that differ between nodes:** a node is to take a peer's larger object instead of refusing it (Open items), before
Ath deploys. Agreed with the coordinator, not in 0.8.4. Written on `feature/extent-sizes`; its three tests seen failing without the
code, and with it the store's tests pass (live-a, release, 22:43Z: 183 passed, 1 skipped as root). Left: the whole suite.
**Branches, part of every merge:** the forge holds every commit GitHub does; a branch merged on both servers, squashed ones
after a check, is recorded by name and tip in COMPLETED.md, then deleted on both. The squash-merged ones were done on
2026-12-10; `feature/repair-bound` and `feature/replicator-rounds` are kept, not proved landed.
**The design is:** `TODO/2026-12-10-lease-records.md` on
   `feature/lease-records` (worktree `build/wt-lease`, pushed). Each record carries the dot of its commit and the head's clock
   judges a deletion, so a release leaves the table at once; one epoch floor for the table keeps any epoch from being reused;
   an epoch for a name with no record is set at commit; the bound refuses a new name, never a fold.
   **State (the branch's tip b5a17f76, pushed; 93 of 93 lease, clock and claimed-collection cases pass at a70393dd, live-a, Clang Release, 11:02Z; since then formatting only):** the fold, the commit rules,
   the codec, the tests (the two through the contract and the real exchange among them), the fuzz corpus, the fence, the changelog and the guide are written; so is `heads/clock.{h,cpp}`, used by nothing yet.
   Two faults of our own found on 2026-12-10 and closed there: 65,536 of the longest names come to 270 MB, past the 128 MiB a message may be, so a new name is also
   refused past 16 MiB of entries (`LeaseSpace::has_room`); and the list of unconfirmed claims kept a lost claim's name for ever.
   **Each of the 18 rules taken out once fails a test** (`build/lease-broken.py`, live-a, 11:05Z). Next: the clock's users, a holder handed its `GrantId` (`Acquisition` and `read` carry it, the guide's
   "Fencing" says to send it) and the ledger's rule, best after
   DurableStore has brought `feature/clock-growth` in. Then Lir is sent the design: it builds nothing on leases for wills until then.
2. **The clock every head carries, slow.** It gains about one author per new, wiped or replaced node and loses none; a host's
   `ExternalIdentity` origins would make it fast, and no hosted system checked passes one. Branch `feature/clock-growth`
   (worktree `build/wt-clock`, off develop): two of three parts are written with tests, **the new tests seen passing, the suite not yet run**
   (build-host-3's `/root/clock-run/`: without the fix 4 of the new tests fail, with it they pass; the whole suite, 2026-12-10: 1320 ran,
   1315 passed, 3 skipped, 2 failed, the two `LeaseSpace` tests written to fail until the lease records are done):
   - The ledger. A release copied the whole clock into the record of each object it named, 24 bytes an author; the trie
     refuses a record over 16 KiB, 682 authors; and the frame was journalled before that refusal, so the node would not open
     its store again. Now a record names only origins whose claim a release took, and every change is worked out before its
     frame is journalled. One assertion changed: `AClaimFromAnUnseenBranchSurvivesAPartition` no longer expects a remove entry
     for an origin nothing was taken from.
   - `remove_objects` refused a clock of more than 4,096 authors, the bound meant for its object ids. Now 65,536, a head's own
     bound (`message::max_remove_clock`).
   - **Not written, needs a design: retiring authors.** A head holds 65,536 authors (`heads/record.cpp:210`, `:222`), past
     which every commit of that space fails, and an object claimed by 682 different authors takes no more claims. The clock
     serves only whether a mutation is already held (`heads/space.cpp:403`), which claims a release may take, `own_head` and
     `heads/caught_up.cpp:353`; soon the lease records' dots too. A fold joins clocks, so an author dropped on one side comes
     back unless both agree it is retired; a retired author's claims must still be releasable, and its dots respected.

- **0.8.5, before DurableStore (the coordinator, 2026-12-10):** branched from the 0.8.4 tag, two things only: repair's credit fix
  (`feature/repair-credit`) and the collector's fix. Gate once on the final commit: check, release, clang, TSan. Lir's heal test only if head
  convergence changes. DurableStore then goes on top. The coordinator has the answers on repair (below); it waits for the runs' figures.
  **The 8 of 9 was the case's fault (2026-12-11):** it left `store.extent_size` at 1 MiB, and a store refuses a pushed object past its extent: 26
  pushes to one node, none landed (`/root/gate-084/credit-diag`). With the stores' extent right the fix reaches 9 of 9 (`credit-diag-extent`). Folded
  into the branch (c4193c24) and told to the coordinator. **The old code with the right extent (`credit-red-extent`, build-host-1,
  2026-12-11): 6 of 9 in both cases, and stuck:** no pass ran at all, 307 of 307 s at 1 MiB and 100 KiB/s, 160 of 160 s at 16 MiB and 3 MiB/s,
  each refused for credit of one extent. To work out for the notes: what would free it, and from which speed and window it starts. A cluster of nodes with different extents does this on real nodes: `feature/extent-sizes`.
  Read, not traced: pushes and pulls share one queue, a push past the bank stops the whole step, pulls included, and the survey is not asked again when
  a peer pulls the object itself, so the holder keeps a stale list until an inventory or membership change, or a restart. Told the coordinator
  (2026-12-11), with: 8 of 9 is one lacking node, so "never sticks at one extent" is not to be relied on until the runs are read.
  **A second repair fault, ours (read, 2026-12-11; test written, not run):** a pass ended complete with objects still waiting on a retry (a pull a
  peer promised to send, a deferred push, a failed pull), so `Repair` rested and no pass looked at them until an event or a new list. Live nodes run the
  same `pass()`. Fixed on `feature/repair-credit` (local): `RepairResult::retry_in`, and a resting repair wakes then. Test:
  `StoreRepair.ARetryLeftWaitingWakesRepairWithNoEvent`; it must be seen failing without the `repair.cpp` and `distributed_store.cpp` change.
  Not the cause of 8 of 9.
- **Answered (2026-12-13, Decisions):** holders per commit (Lir's and Aonbharr's, below) and range erase (above) are both accepted as general features.
- Waiting on it: Mimir, Ath, Lir, Ilmarinen 0.1.1. **Install hold:** neither 0.8.3 nor 0.8.4 on a Pi itself until the coordinator lifts it.
- Open, not the cause: a peer that missed an ask stays set aside for `dead_after` (30 s) after the heal (`_stalled_until`), so the first
  push after it is refused here. Should an answer clear it?

**GitHub CI** (the maintainer, 2026-12-10: "There absolutely should be Github CI. But it should work properly"; the order is
the coordinator's `github-ci-order.md`). The latest runs on develop and main passed; the old failures were the heal test
(above), a test race fixed in 0.7.1 and a compile error fixed in 0.8.2.
Written, not run or pushed: `build/wt-ci`, branch `feature/ci-packages` (a745a8c): `ci.sh` and `ci.yml` install Dannan's
package at the exact pin, for every job but `sanitizers`, which stays on a source build until a sanitized Dannan is
packaged (0.16.0). After the 0.8.4 tag: run the jobs' commands in a trixie container on a claimed Pi (docker is on
build-host-3), merge to develop, and report develop's and main's runs to the coordinator.

**2. In progress: DurableStore** (`2026-12-01-acceptor-store.md`; its last two sections are what was settled with
Mimir). On the 0.8.x line, Dannan 0.14.1. Branch feature/durable-store, worktree `build/wt-durable`, not pushed, tip 4a247983: the gate commit
5fc3567e, `feature/clock-growth` and `feature/owed-counts` are merged into it, 0.8.5's work still to come. **Its first build since those merges,
and the suites they touched, pass:** 226 of 226, none skipped (build-host-2, Clang Release, 4a247983, 2026-12-11 10:27Z, fixtures set; agreement, context, retention,
SimStore, DistributedStore, messages, owed copies, clocks, registers). Four rules taken out in turn, each
failing its one test and no other of the five run (10:29 to 10:31Z, `/root/collect/durable-broken/`): the old CONTROL claim's answer (`Context.EachNounCompletesOnTheCallersStrandOnATwoNodeCluster`), `whole_cluster()` answering
false, `founder` ignored, the rosters ignored (the three lone-node cases). The whole suite waits until it stands on 0.9.0 part 1. The code is written and its 21 tests (`AgreeDurableStore.*`) pass on build-host-2 (release build, 2026-12-10), the three for the
damaged last write seen failing without the note. The whole suite with them: 1340 ran, 1337 passed, the 3 permission cases
skipped (rerun them as nobody). Dannan has the results of the note and the listing
test, and Ilmarinen the restore test's. Dagda 0.8.x does not use `dannan::agree`; Dannan's `recover()` fix is in 0.15.0. **It merges after 0.9.0 part 1** (the coordinator). What is left is its suite and squashing it onto develop. Values: Mimir now wants 512 MiB (Redis's limit), in place of 256 MiB; the format allows it.
`dagda-agree-bench --large 536870912` (written on the branch, 450e75d, not run) keeps one of exactly that, checks one a
byte over is refused, reopens and reads it back, with times and peak memory. A keep holds about two copies of its value in
memory and compaction one more; a small keep queued behind a large one waits for it, though the design says otherwise.
Over about 120 MiB Dannan's session limits refuse the accept: Mimir and Dannan settle that. Mimir 0.3.0 ships with a lower, measured limit and 512 MiB follows later (Mimir, 2026-12-10): on three
real nodes over loopback 8 MiB committed in 0.6 s and 64 MiB and up missed the deadline; it will send the figure, which says
whether the 16 MiB default of `max_value_bytes` will do. Small keeps waiting behind a large one matters to it, and does not hold the merge. Dannan suggests large values as
Dagda objects named by a small record: nothing tells the collector that an acceptor's record names them, so Mimir is told
not to build on it until that is designed and tested. Owed to the coordinator after this release and before 0.9.0
resumes: one page on how a committed record names its pieces so the collector keeps them (pieces never committed, and
for how long; a record replaced or deleted under a reader; a replica with the record and not its pieces; API only or a
format change). Mimir marks and sweeps nothing. **Its crash and fault rules, each taken out
once** (build-host-2, Clang Release, 4a247983, 10:33-10:46Z; 30 rules, `build/agree-broken.py`): about half had no test that failed without them, the whole full-disk path among them. Tests written
(`feature/durable-store` 34242a42, local): `AFullDiskRefusesTheKeepAndNothingElse`, `OneFailedSyncAmongGoodOnesStopsItAndWhatTheNextOpenReadsIsDurable`, `ABatchWithAHoleInItIsCutWhole`,
`AFrameAfterOnesWrittenLaterIsLostState`, `AnOlderMarkerIsLostState`, and three made stricter; 26 of 26 pass (build-host-2, 10:46Z). Then the rest of the missing tests and
the two faults below: **30 of 30 pass at c7747f26 (build-host-2, Clang Release, 10:59Z), and every rule taken out fails a test but the three below.** Claim `agree` is released.
Rules that stay without a test, and why: the directory sync after a new segment (the marker's own directory sync follows; only a disk that keeps a rename and not the earlier create needs it, which
the simulated disk cannot do), the sync after a cut batch (needs a disk that writes back unasked), and a name whose value is gone (any missing frame is a gap first; a guard against our own compaction).
One rule was dropped as dead: a gap before the newest segment, which the marker's synced number always catches.
**Two faults at open, found by reading (2026-12-11), mended on the branch, green, and each seen red without its mend (10:57Z):**
1. After a failed sync Linux may mark the pages clean and keep them cached, so the next open's sync succeeds and writes nothing; a vote read from the cache is answered from and lost at a power cut.
   Open now writes again the frames after the last sequence vouched for, then syncs, and refuses to open if that sync fails (`WhatAnOpenReadsAfterAFailedSyncOutlivesAPowerCut`, over a cache of
   the test's own, by the byte). Dannan (10:50Z) agrees, has no such log, and proposes a `sim::Disk` mode for 0.16.0.
2. A process that died between the marker's rename and the directory's sync left a name nothing made durable: a power cut then brought the older marker back beside a segment it does not know, and the
   store refused to vote over nothing lost. Open now syncs the directory (`AMarkerReadAtOpenOutlivesAPowerCut`). Read through and sound as they are: the marker's own bytes (always written whole),
   the floor (an old segment goes only after the marker's directory sync), the note (claims less when lost).
Then the same bench for keeps a second, one space and eight, beside
the device's own sync rate (its directory on the disk to measure, nothing else running there), to Dannan, Kvasir and Ath
(Kvasir asks that no shared log be built before the figures). The changelog entry is written. Squash the WIP commits
before the merge.

- Status does not publish the two owed-copies counts, so an operator cannot see when the next node may be taken. Add
  `dagda.store.owed` and `owed_control`: written with their tests on `feature/owed-counts`, built and passed in the run above. For
  DurableStore's release, with the page.
- **Docs gate, found 2026-12-10:** 0.8.4's docs step failed on two undocumented options in `store/availability.h`; fixed in
  1d9ab558 (comments only) and the step passes. The gate reads only the headers listed in `docs/CMakeLists.txt`, so a branch can
  pass with a new header unread. The headers each branch changes are now listed (durable: `agree/durable_store.h`,
  `ledger/retention.h`, `store/messages.h`; credit: `store/repair.h`; extent: four; lease: four), and their public declarations
  need comments before those releases: durable's, repair.h's (on feature/repair-credit) and the lease headers' are
  written, each checked against the code, and those three branches pass docs-check.py; extent's other four are written too, and it passes
  once repair.h's comments reach it with the credit branch. Check from `build/` with `python3 docs-check.py wt-<name>` (the Mac's Doxygen, a second).
**Found answering Aonbharr (2026-12-10; answered from the code):** a commit refused because no node holds an object it
names says so only in `MutationEvidence::why`. Give it a typed reason. No test writes an object again after its claims
were released and commits it beside the sweep: write one (a repeated write resets each copy's age, which is what keeps it).

**Found answering Lir on wills (2026-12-10; answered from the code, no test), two gaps, neither in 0.8.4:**

- The lease table's limit: item 0.
- **Lir's need, after 0.8.4, for the maintainer to agree first:** a register commit that answers once another present node
  holds it, naming that node in `RegisterEvidence`, by the deadline and without a majority, the object it names held there
  too. Today `RegisterEvidence` names no peer and `RegisterOptions` offers no majority (`SpaceSpec::majority` does). It is a
  hole by the project's own rule (a call returns evidence for what happened on more than one node), not Lir's alone. Wills
  wait for it. Recommended: ask for a number of holders on the commit, the majority being one choice of it.
  **Aonbharr asks the same (its G9, 2026-12-10):** an upload answered as durable can lose its register entry with the one node that took
  it. It wants the choice per commit, the count in the evidence, and "stands here, short of the holders" apart from "refused". It is told
  the recommendation and no release. A confirming node holds the head and the tree's nodes, not the DATA named (placement answers for that), and only
  nodes that keep stored copies count, so an edge member does not. With it, a fault in SimStore that leaves a commit unfinished: there is none.

**Ath's finding on 0.8.2 (2026-12-10, via the coordinator), a defect: written** on `feature/durable-store`, as its own
commit so it can ship alone: in a cluster of one, a read of an object the node does not hold ended unavailable, never
not_found. Dannan 0.14.1 has the roster the fix needed (`Nodes::members()`: persisted, only a retire shortens it). With no
peer asked, not_found now needs that roster and the known nodes to be this node alone, and the host's word
(`DistributedStoreOptions::founder`, Decisions). Three tests (`DistributedStore.ANodeThatIsTheWholeCluster...`,
`...ThatMayHavePeersItHasNotMet...`, `...WhosePeersAreDown...`), passed in build-host-2's suite, and each seen failing
with its rule out (2026-12-11). Ath is told (10:32Z) that it must set `founder`, and that it is in no release yet. The same branch
has the guide to restoring a node and the lease guide's word on splits.

**3. Then Manannan's pair (asked 2026-12-10):** Manannan's feature/dannan-0.15-tip (now 90b8193; its history was rewritten 2026-12-10) needs a Dagda commit that
builds and passes the suite on Dannan crypto-ports 5a52e08 (ba71d8a, b4f9240, b0be855): wrap2 with 0.8.3 and the
seven headers taking a clock instead of `steady_time_source()` (the 0.9.0 port onto the tip, below). Send it the
Dagda hash, the Dannan hash and the suite count.
Manannan found (2026-12-10) that wrap2 installs the fixture `cluster.h` without the `crypto.h` it includes; it must be
right in 0.9.0. `test/package` would have caught it, but wrap2's gate did not run it. Fixed in `build/wt-wrap2`
(`crypto.h` in `DAGDA_INSTALLED_FIXTURES`; `test/package` compiles each installed fixture header alone): committed
there, not pushed, not built. First run `test/package` against the prefix, seeing it fail without `crypto.h`, then push
and tell Manannan. The pair's gate and 0.9.0's run `test/package` too.

**wrap2 gated (2026-12-08), pushed, not merged:** feature/wrap2 8f429dd (0.8.1 and 0.8.2 merged in; the collector's
register-space classes exported for the hidden-visibility build) against Dannan ea4a465 by commit, built into a
prefix by `build/pi-wrap2-d015.sh <rev> <host> ea4a465` and passed as `DANNAN_PREFIX`: 1328 ran, 1325 passed, the 3
permission cases passed as nobody. Manannan pins the pair (its root changes were already in); Dannan told.
7ee4201's sanitizer steps stay reverted (0b16b81) until Dannan 0.16.0's sanitized debs.

**Next, in order:**
1. Any live fault from Ilmarinen.
2. After 0.8.1 and wrap2:
   settle whether a claim taken before its commit survives a later commit's clock. Then one shape
   for a **staged hold** (write to commit: durable, released on commit or drop, a per-session bound, expiring with a
   dead writer's lease, never freeing on a timeout of the owner's census; Ath's terms, its design 4.10; Ath's
   port, `ath/fs/ports.h` StagePins: `stage(session, object, deadline, executor, done)` idempotent per pair, refused at
   the bound; `unstage` once the naming commit is durable, unknown pairs succeed; keyed by Ath's per-mount session,
   or by a Dagda lease or writer if the shape says so; Ath's flush: put, stage, commit, unstage), which Ath (stage pins, its decision 24), Aonbharr, Ilmarinen and Louhi (register-named objects: task definitions over 64 KiB, images; the coordinator, 2026-12-07) all need, to those four, then the
   maintainer. Then the shape of moving Macha's owner pass (`Node::collector()`, automatic maintenance off) into Dagda's
   maintenance goes to Macha; Macha changes nothing until then.
   Two gaps to settle after it lands: with no owner, CONTROL is never swept (released register tree nodes pile up);
   one behind or stalled space shuts every destructive gate on its node, the owner's included.
4. The rest of 0.9.0 (no 0.9.0 gate step before Dannan 0.15.0 is tagged, the coordinator 2026-12-07): the v20 prepare phase (the old-to-new map, its exchange, v20-ready in health; design detail
   first); the WrapSigner on the node's ML-DSA-65 identity (Dannan's identity work landed on crypto-ports; waits
   only on the 0.15.0 tag; the advert itself is unsigned, `wrap2.md`); the consumer registration
   (`register_migration_consumer(name)`, `migration_done(name)`, `2026-12-06-layout-v20.md`). Then the v20 cut (forced: a release after the prepare), on
   Dannan 0.15.x, contract 9: formats and wire, `dagda-migrate --to-v20` re-keying the store and re-sealing the
   ledgers and heads under the new node-local key as it re-ids, the root's v1 load ending at `migration_done()`, a
   post-cut node with no v1 key. Also in 0.9.0: the follower-lag fix
   (Lugh's P8.5, slice 2's first step; `COMPLETED.md` "The follower's lag"): claims batched per round, a history push
   told what the peer holds, accept as soon as the peer's history lands; after the prepare code, before the gate;
   Lugh's bench runs once, at the 0.9.0 gate (the coordinator, 2026-12-07).
**Paused by the maintainer's order of 2026-12-07** (nothing below starts until the 0.9.0 line is done):
5. Node retirement (`2026-12-07-retire-and-edge.md`, the maintainer's answers 1 to 6): first the contract shape to
   the maintainer (the report's types, the `check_retire` route, the step's API, the contract version); it can go
   while 4 waits on Dannan. Built on his approval: the survey-fed signal, the remote check, the whole-node report
   (extents, heads' quorum without the node, registers, claims, leases), demotion into the cache, the collector's
   priority hint, the retire step.
6. The lease-bound secret for Manannan (`2026-12-01-lease-secret.md`); it takes IoC items 2-6, 8 and 9.
7. Aonbharr's asks (after 0.9.0, once called 0.11.0, the coordinator 2026-12-07; the release set when cut, then Tir ML, Ath and
   Aonbharr told; `../aonbharr/TODO/2026-12-06-requests.md`, "Dagda"): G6 (merge concurrent remote reads of one id: **already built**, `SharedFetch`,
   `distributed_store.cpp:511` and `:2924-2972`, found 2026-12-23; tell Aonbharr with the design); G1+G2 (large objects as extent manifests, streamed writer, ranged reads; Tir ML's needs fit inside Aonbharr's: whole
   writes, reads whole or by tensor range, no resumable uploads; design to the maintainer first; Ilmarinen's two requirements: refusal after the last byte, nothing claimed on refusal or
   abandonment, never buffering the whole object; whether Macha's extents come through Ath to settle with Ath); G5
   (measure a million-entry register space, state a bound); G3 (cluster-decided `RegisterExpect`, options to the
   maintainer).
8. Ath's collection point: the reachability provider's head and claim clock as a point Ath can trust for
   collection. The port shape goes to Ath before building. Item 5's collector hint uses the same collector: settle
   the two together. Ath is told (2026-12-07) that providers are unioned and register-map refs keep a piece.
9. Ath's space reservation per domain (Ath, 2026-12-07; Ath decision 17, `../ath/docs/operations.md` D.9): reserve
   bytes across the full replication set, all or nothing (ENOSPC otherwise); durable across restarts. Owned by the
   session until the fallocate commits, then by the file: a reservation id in the committed metadata, shrinking as
   pieces land, released on truncate, punch-hole or unlink; an uncommitted one dies with its session. Collected like
   a piece, through the reachability provider (item 8). One hosted system's ask: find whether another needs it
   (Aonbharr's streamed writer, Macha's extents, Lugh), then the port shape to the maintainer before it goes to Ath.

**Known dependants (Ath's audit, 2026-12-08, via the coordinator):** nothing unbuilt in 0.8.2 blocks Ath's three-node
merged-engine mount. Ath is the first client to run a filesystem namespace on `Context::heads()` (its own SpaceSpec,
codec and merge; `Mutation::introduced`, watch, changed): expect API questions. Ath runs one domain per node with no
reachability provider for now and accepts that the pieces it writes leak (not lost) until the domain-per-filesystem
work lands.
Mimir 0.3.0 (feature/checkpoints) links 0.8.2: shard checkpoints as Objects at `replicated`, the head in register
space `mimir.checkpoints`; documented API only, and it tells Dagda before relying on more (the coordinator,
2026-12-10). Told of 0.8.3 when staged, as are Lir, Ath and the coordinator.

**Waiting on others:**
- Dannan: 0.15.0's tag. Step 4's Ports commit landed on crypto-ports as b0be855 (untagged, Dannan's 1550 passed):
  `Ports{time, wall, environment, files, log, crypto}`, `Node(io, const Ports&, NodeConfig)` (NodeConfig loses time,
  wall and log), `storage::PosixFileSystem` built by the root with every `FileSystem&` default and
  `posix_file_system()` gone, `storage::FaultingFileSystem(FileSystem& inner)` faulting per path prefix (give the
  errno explicitly), `storage::Location(files, path)`. Dagda ports onto it in 0.9.0, the 3 permission cases onto
  FaultingFileSystem, run as root unskipped. Then
  b4f9240 on crypto-ports (Dannan's gate 1552/1552) removing `contract::steady_time_source()` and
  `system_wall_clock()`: a constructor clock is required and moves after the last required parameter; an options clock
  defaults to nullptr and throws std::invalid_argument naming it; the root builds a `contract::SteadyTimeSource` and
  `SystemWallClock` and hands them in. Changed: agree/{agreement,registers}, dns/resolver, http/{client,server},
  listen/{connector,limits,listener}, membership (self, dead_after, time, wall, known, forget_after, limits),
  net/{channel,client,fanout,scheduler,server,session} (ServerOptions::time, SessionOptions::time required),
  reach/{connectivity,dial_back,inbound}, sched/{class_gate,class_waits,retained_memory (time last),worker_pool},
  status/{activity,observation,readiness (wall first),telemetry}, supervise/{startup,subsystem,supervised,supervisor}.
  It removes the `steady_time_source()` overloads, which Dagda's own default arguments use: `register_map.h:255`,
  `replica.h:109`, `collector.h:68`, `retention_ledger.h:25`, `data_work.h:141,284`, `durability_domain.h:62`,
  `local_store.h:209`, and fixtures); libdannan-asan-dev and libdannan-tsan-dev (`/opt/dannan/{asan,tsan}`) and
  libsha1dc-dev in Dannan 0.16.0, arm64 only (Dannan, 2026-12-07). When they are on apt: cherry-pick 7ee4201.
  OpenSSL 3.5 is Dannan's floor from 5f3ee35 on crypto-ports (find_package, find_dependency, Depends); Dagda
  inherits it and names none of its own.
- The maintainer: deleting the stray `HEAD` branch on forge (the coordinator does it); the retirement contract shape,
  G1's design and G3's options when sent.
- Lugh's D9 (P8.7) comes after Next's items.

## Open items

- **A new store is founded at v20 with no migration (asked by Hearth, 2026-12-24; for the v20 work in 0.10.0).** Today `Node::open` always uses `SealingScheme::v19` and always logs the bridge-key WARN, on an empty state directory as on an old one (node.cpp:251-258); nothing founds v20. Hearth has no stored data and wants to begin at v20 under the v2 keys. Told: no option exists now; 0.10.0 is designed to found a state directory that holds no store at v20 directly, the root handing a `StorageKey` derived over the v2 cluster master under a v2 label (default "dagda/storage/2", or the system's own); nothing to pin on until it is on `feature/dannan-0160`, and Hearth is told the commit. The v20 work must carry a forced test for it, and the WARN must not name a tool on a store that needs none.

- **Nodes that differ in `replication` are untested** (found answering Aonbharr, 2026-12-24; read in distributed_store.cpp, not run). The value is read at construction, so a raise is taken node by node at each restart. While they differ, a node at the lower value ranked just outside its own set can drop the copy a raised node sent it (`finish_push`: not among its first `target` owners, that many known to hold it, no local claim retaining it; counted as `repair.local_drops`) and be sent it again: churn, no loss seen in the reading, since it drops only when its own target of owners is known to hold the object. Tested today: 1 to 2 with both nodes restarted together (`NodeReconfigure.AReplicationPolicyChangesOnRestartAndRepairConverges`). Owed: a forced case of a raise taken one node at a time (no copy lost, and it converges once all are raised), and a sentence in the guide on how the value is changed.

- DurableStore, from Dannan (2026-12-15): Dannan 0.16.0 adds a u64 stamp floor to `agree::SlotState`, beside `promised`: it only rises
  and survives a restart as a promise does. A record from before reads as 0, and a store says by a new `AcceptorStore` call (default no)
  that it keeps the field. Names to come when it is on Dannan's develop. **For 0.9.0, not written:** DurableStore writes the record field
  by field, so it reserves the u64 beside `promised` now, writes 0, and refuses a value that is not 0, naming the file (a step back to
  0.9.0 must not drop a floor silently); a test for each. Agreed by Dannan, with one rule more: a lost floor is lost
  state, as a lost promise is, so a store that dropped one answers neither yes nor ready() over the old record; a wiped store starts not ready(). The first Dagda on Dannan 0.16.0 keeps the real value and answers yes.
  **Ruled by the coordinator (2026-12-15, through Dannan): a second field, a Ballot, the slot's "forget floor"**, as durable as a promise. Our format is
  not frozen (v1 only on feature/durable-store, untagged; v2 not written). v2 reserves a Ballot beside the u64 as well: zero, refused when not zero.
  A purge raises it to the erased name's `changed_at`; clearing a transaction's record does not; it only rises. Names and who raises it: Dannan sends them once on its
  develop, and nothing is built on it before. Asked of Dannan: the raise and the erase in one store call and one durable record, so no crash falls between them.
  Also ruled: an intent records the `changed_at` it was laid over; Dannan says if a store must do anything for it. It is `agree::Ballot`, zero for none, under the same lost-state rule, and in 0.16.0
  with the stamp floor, so one `keeps_stamp_floor()` answers for both.
  **On Dannan's develop, df8e2ae1, unreleased, for 0.16.0 (2026-12-16):** `SlotState` (agree/caspaxos.h, after `promised`) has `uint64_t stamp_floor = 0; Ballot forget_floor{};`;
  `AcceptorStore::keeps_stamp_floor() const` is false by default, one answer for both floors and the same for the store's life. Before we answer true: both are kept with the slot's
  record as durably as a promise and come back from load() and records(); a purge erases names and raises forget_floor in one keep(), both or neither; a store that lost a floor has
  lost state and is not ready() until recover() has caught it up. The store never computes or raises a floor, it stores what `Held::slot` carries. While any replica answers false,
  guarded transactions are refused there. No store reads an intent; its record is format 2, 40 bytes longer.
- DurableStore, from Dannan (2026-12-10, its 0.15.0, 975ce49, not tagged): names that hold only a promise are listed and loaded
  too; `recover()` waits 11 s and refuses a deadline within that; a store that forgot an answer must recover, from a majority of
  ready peers; the `agree.names` answer has a new field. Our promise-only test
  (`AgreeDurableStore.ListsEveryNameWithAnyStateThoughItHoldsNoValue`) passes, and Dannan is told (2026-12-10). 201eabc fixes `Agreement::forget()` purging a name written
  after its tombstone: no interface change, but an answer may be committed and not forgotten, with the newer value and why.
- **Dannan 0.15.0's atomic commit, for DurableStore at 0.9.0** (Dannan, 2026-12-11; feature/crypto-ports ebdc4da, not tagged). The store keeps
  `AcceptorState::set_version` with the state; one stored before 0.15.0 has none and is given its slot's `served` version (DurableStore ships first on 0.14.x, so such stores
  will exist). **Given once, durably, and to every name of the slot before that slot's record can change** (settled with Dannan, 2026-12-11; not at a name's first load: a
  name nobody loads before the slot moves would get the later set's version, and a forgotten name could come back). So at the first open on 0.15.0, before the store
  answers anything, the `served` version is written down once per slot, and a state without a version reads as having that one. Test first: a store the 0.14.x release
  wrote, a name never loaded since, the slot moved to a newer set, then the name loaded: it has the old set's version. A state older than the serving set's is answered as never accepted. `AcceptorState::replaces`:
  where it comes with a value, the value replaces what the store holds, is not merged into it, and the flag is never stored; a test for each.
  Also: wire version 3 only, so a cluster restarts together (for 0.9.0's notes); an own HlcClock supplies `out_of_bounds()` and `now()` can refuse more than 5 s ahead of
  the machine's clock (with the hybrid clock answer); every component's logger needs a sink (`status::NullSink` for none); a failed `advance_counter` moves nothing.
  Being built: libdannan exports only what is marked `DANNAN_API`, and Boost.JSON; `dannan/listen/detail.h` and `dannan/http/head.h` go. Dagda names nothing in a
  `detail` namespace of Dannan's (searched, 2026-12-11); a link of all targets, tests and fuzzers against that build is the real check
  ("Resume here", item 7). Also in its changelog: custody v2 with `dannan-custody upgrade`, cluster key v2 (`cluster_key_v1` for 0.15.0 only), `Nodes::stand_down`, the library package libdannan0.15.

Owner Dagda unless named; each waits on nothing but its turn unless stated.

- **What the library still names itself (2026-12-15):** listed by file in `known()` of `contract_ioc_check_test.cpp` (on develop), which fails on
  any other and on an entry no longer needed. Clocks: none left on feature/stage-clocks. Threads: item 13. State: `exchange.cpp:52`'s thread_local offer, the
  migration's temporary-name counter. Temporary and quarantine file names take the first free number now, no clock. The defaults item 14 names are gone.
- **IoC fixes** (audit with the coordinator, 12 items): after the mission, but items 2-6, 8, 9 with the lease secret.
  Item 13: Dagda's own threads and timers run on real time, so `test::run_paced` (`test/fixtures/sim_nodes.h:39-64`)
  holds simulated worlds to real time in every consumer's suite; fix with injected executor and clock ports stepped
  by the test, which also puts Dagda's threads and disk on the SimNodes schedule. Item 14 (found 2026-12-13): five library
  headers default a parameter to a process clock, a process-global default the rule forbids: `heads/space.h:392` (`SpaceServices::wall`),
  `heads/register_map.h:260` (`steady_time_source()`), `ledger/collector.h:70`, `node.h:337`, `store/local_store.h:212`. Mend: no default,
  the root passes the clock; the check test below must fail on each. Then an IoC check test (port
  Lugh's), the 3 permission cases onto the file-system port's fake, and `CLAUDE.md`'s "only process global" line.
- **Nanny audit item 11** (`2026-11-29-nanny-audit.md`): `heads/replica.cpp:1549-1551` stores orphan records from a
  scoped, authenticated peer with no bound before truncation. Low risk; a bound, test first.
- **The pool's `seals`**: `store/storage_pool.cpp:1401-1419` sums every field but `seals`.
- **Sanitized Dagda packages** (Macha; the maintainer's "Sanitized debs only", 2026-12-07; after the mission):
  libdagda-asan-dev and libdagda-tsan-dev under `/opt/dagda/{asan,tsan}`, with the first Dagda on Dannan's sanitized
  debs: Dagda's first release on Dannan 0.16.0, not 0.9.0 (Dannan, 2026-12-07; consumers told), in the deb workflow. No backport (Macha). Send Macha, Ath, Aonbharr and Lugh the names when on apt.
- **SimStore majority-split case** (`build/sim_store_majority_split.cpp.txt`): rerun before Ilmarinen relies on it.
- **Extent size** (small; before Ath deploys; not in 0.8.4). Nothing makes nodes agree on `extent_size`, and a peer refuses (413) an object
  larger than its own. Design, what assumes one size, and the tests to write: `TODO/2026-12-10-extent-sizes.md` on `feature/extent-sizes`
  (pushed, worktree `build/wt-extent`). Three tests written at 1cba1021: repair's push past the bank, an object past its
  class's budget, two nodes of different extents. All three were seen failing, each for its own
  reason (2026-12-10). All the code is written after them, the pulls included (the largest object each node may answer with is kept in its state and advertised), syntax checked. Every test, the guide and the changelog are written too. Left: its first build and the store's tests (running on live-a, `/root/extent-red`), then the suite.
  - **Decision (2026-12-10):** the arbiter keeps its refusal of what a class can never hold, because a test moved from Macha pins it. The
    store's one way in, `store::admit_data`, charges such an object the class's whole budget instead.
  - **Decision (2026-12-10):** repair owes only for an object started past a full bank. What pulls in flight cost past the credit stays
    forgiven, as today: charging it would slow a rejoin, and needs its own measurement.
  - **A fault of the releases, proved by a red test (2026-12-10): repair never pushes an object that costs more than its credit can
    bank**, and pushes nothing queued behind it. The cost is the size times the owners lacking it, the bank the larger of an extent and five
    seconds of the link, capped by the window and the transfer pool. **Narrower than first said (read from the code):** it needs two or more
    lacking owners and a small bank (16 MiB extents, two owners: a link under 6.4 MiB/s or a window under 32 MiB). Every node queues in one
    order (fewest copies, then id), so owners that repair pull the object themselves and it clears; it lasts only where the lacking owners
    cannot or do not pull (maintenance off, no device, the reference not known there), as in the red test, where only the writer repairs.
    **Decision (the coordinator, 2026-12-10, replacing the release of its own): it ships with DurableStore**, if a test of three nodes that all
    repair over slow links sticks on the released code, so 0.8.5 is back on. The release notes
    say how a node shows it: `repair.gate.last` is credit and `repair.gate.credit` rises while the copies stand still and
    `repair.last_credit_bytes` stays at the full bank.
    Branch `feature/repair-credit`, 3c99e501 on the candidate, worktree `build/wt-credit`: the fix, and tests for its four
    conditions, the three nodes, and owners that do not pull (the red test).
    **On the released code all five fail (build-host-1, release, 2026-12-10), the three nodes too: 6 copies of 9 after 307 s of repair's time.** By
    the code it is for good while the cluster is quiet, which corrects the above: a node asks its peers again when they shrink, when membership
    or its inventory changes, not when they gain (`AvailabilityService::refresh`), so one whose owners have pulled the object still counts it owed twice
    and waits. An ordinary commit changes the inventory, so a cluster being written to gets past it by steps: slow when busy, stuck when idle.
    **On the fix (8622b18a, build-host-1, release) all five pass, and `StoreRepair.*` with them: 96 passed, 1 skipped (a permission case, root).**
    Added since, 4374009f: the three nodes at 16 MiB extents over 3 MiB/s (Ilmarinen's links), run on the fix and the old code on build-host-1:
    `/root/gate-084/credit-live-{green,red}`. **It fails on the fix (8 of 9); see 0.8.5 under "Resume here".**
    It starts where size x lacking owners passes the bank: the larger of an extent and five seconds of the link, under `max_window_bytes` and the
    buffer pool less four extents. Two lacking owners and 16 MiB: below 6.4 MiB/s, or any speed with a pool under 96 MiB.
    A new object's first spread does not go this way: prompt replication sends the second copy, and from 0.6.0 the owed-copies thread the rest.
    Repair's push is left with copies lost later, objects from before 0.6.0, and debts whose record was lost. Say so in the release notes.
  - Also there at equal extents: the arbiter refuses for ever what is larger than a class's whole budget (`data_work.cpp:155`).
  - The maintainer set the largest piece of Ath's first volume at 1 MiB, to be measured. Ath is told: supported, every node set the same,
    not gated, and G1's cut undecided.
- **Docs backfill**, most-used first: `Context` and the contract versions, heads, durability and AckLevel, repair.
- **Later work, unscheduled:** the notifying TimeSource for the TSan stalls and `dagda.spaces` readiness; D9 logs
  (Lir, Lugh, AthenaSIP), D1/D2 placement per space, contract v2 (Mimir); FetchContent beside a FetchContent'd
  Dannan; config from YAML with `dannan::config` overrides; D-5 parallel head replication; D-2's interim; Dagda's
  public results as `Outcome<T>` in a minor of their own (the mapping is in `COMPLETED.md`, 2026-12-02); Space
  following Macha's short-file rules (b0b037c), test first; power-cut cases for `dagda-migrate`; the stack plan's
  items (`2026-11-20-cluster-stack-placement.md`, "Dagda"); Dannan reuse not yet checked (durable directory
  syncs, `test::RecordingSink`, fuzz targets, `test::SteppedTime`), each verified
  against the code first; coverage gaps toward about 100% (0.6.0: 94.0% lines, 96.2% functions).
- **Known, no mechanism found:** the heap abort in the opt-in delete stress case (no stress runs); one macOS TSan
  `mutex lock failed`; two clusters in four-reader local read throughput.
- **Kept as Macha's, to change later in Macha first** (the maintainer, 2026-11-05): a mutation that changes nothing
  still commits its clock; a policy commit carries no dot. Also Macha's: the pool's `get` stops at the first
  backend's empty answer; the trie pins age on the node's time source.
- **Cleanup, once wrap/2 lands** (live-a left the build cluster for good on 2026-12-19, reinstalled as a live Macha node: nothing of ours is left there to clean, and it is never touched): build-host-1
  `/root/dagda-wrap2`; build-host-2 `/root/dagda-wrap2`, `/root/bridge-tests.tar`, `/root/vis.tar`, `/root/vis2.tar`,
  `/root/ci-keep-dannan.sh`; the local `build/wt-develop`. (0.8.0's on build-host-3 and live-a removed 2026-12-07.)

## Decisions

- **28 December, going back to v18 keeps the record of deletes.** It is re-sealed with the other ledgers and not a cause to refuse, unlike claims that name their space: v18 never reads it, so nothing is lost by it, and a delete it records is still true when the state comes forward again.

- **The seal's new envelope and the way back** (the coordinator, 28 December). In 0.9.0: both forms are read, and the new one is written only after every member runs 0.9.0 and the operator closes the way back by a recorded step, since an older build cannot read the new form.
- **A read's wait for memory** (28 December, Dagda's own, on the coordinator's order: refused at once when it can never fit, woken and not polled, a deadline on every background read).
  - What a class may ever hold is worked out from the budget's stats: capacity, less control's reserve, then foreground's, then the loader's. Not from Dannan's `Budget::declare`, which takes the reassembly reserve off too and throws when the numbers cannot be told apart. The next Dannan pin adds floors for the loader and for speculative work: they go into this sum with the pin.
  - One wait for each read, in place of 25 ms slices, so a read keeps its place in the queue. A caller only sets a flag to cancel and wakes nobody, so one thread looks at the flags of the reads that wait and wakes the budget; it sleeps when none waits.
  - Memory is taken before the DATA credit, so a read that waits for memory holds no credit from work that needs none. One extent serves the local stage and the cache.
  - A background read with no deadline of its own waits `control_call` at most, and its owner tries again; a foreground one waits `call_no_progress`.
- **28 December, the coordinator accepted Dagda's change to who sends CONTROL:** the nearest holder sends first; an object still on a peer's list after five to ten minutes (the default `control_retry_ceiling`) may come from any holder, which asks the peer first. Reason: a nearest holder that cannot deliver left the object with nobody to send it.
- **How a peer is sent CONTROL (28 December, Dagda's own):** repair keeps no queue of ids, only a cursor for each peer in its survey list and at most 1024 refused ids, so it adds no queue that grows with the store. (Since the any-holder change it also keeps, for each peer, the survey's list of one ceiling ago and the one before, so what a peer lacks may be held up to three times over; its cost is to be measured with the survey's.) A peer that does not answer the question is sent nothing and rests until its retry; the others go on. Objects short of copies go before DATA, the rest after it. The nearest holder sends an object; what the peer still lacks a retry ceiling later (five minutes) goes from any holder, or one that cannot deliver would leave the peer short for ever. The full list of choices is in `2026-12-11-repair-unnamed.md`.

- **CONTROL's push takes two turns, around DATA's step** (28 December, Dagda's own; accepted by the coordinator). Objects with fewer copies than the copy count go before DATA; those short only of "every node" go after it. Reason: CONTROL names the DATA, so losing it costs more; a joining node's whole CONTROL set does not hold DATA back; and an id in both classes cannot share DATA's queue. In the guide (background-work.md).
- **Repair's second list also reads the declared and register spaces while the inventory is missing or incomplete** (28 December, Dagda's own; accepted by the coordinator). It stays out of the collector's inventory, and `control_missing_basis` still says `incomplete`. Reason: with no inventory a node would otherwise not know what CONTROL it lacks.
- **With no owner registered, repair copies every DATA object held, except what was claimed here and wholly released (Dagda, 28 December 2026; the design accepted 11 December).** The filter is asked at the push, not in the survey, so a survey needs no inventory; lists made in one mode are never read in the other, and a change of mode asks the peers again. Known limits, in the guide: the counts of copies take in what was released and not yet swept; a node whose owner registers late sends what the owner let go until then, and the peers' owners sweep it.
- **Repair drops a surplus local copy only of what an inventory names (Dagda, 28 December 2026).** With no inventory, or for an object the inventory does not name, the push may send copies and never removes the one here. Reason: with the filter gone from the survey, objects nothing names reach `finish_push`, and the design says that with no inventory nothing is removed. Cost: a surplus copy of an unnamed object stays, as it does today.
- **Repair's second list reads register and declared spaces too while the inventory is missing or incomplete** (28 December, Dagda's own; the coordinator told, 15:18Z). Chosen over having the inventory name a tree in part: it asks no peer, leaves the collector's inventory as it is, and costs nothing when the inventory is whole.

- **A fetched CONTROL copy takes its sender's claims from the reply that carries it** (the coordinator, 28 December). `control_object_reply`
  carries them and they are recorded before the bytes, so there is no moment with a copy and no claim. The cost, one state write on a read
  that fetches, is accepted. A reply in the old form is refused by name. A copy with no standing claim is left to the rule for stranded objects.
- **Repair keeps a second list, from the usable heads of undeclared spaces** (the coordinator, 28 December, 13:09Z). It stays out of the collector's inventory, so the collector frees nothing by it; it counts in `control_missing` with the basis `incomplete`. The limit (an object a value names that its codec does not report) is written where `values_say_references` is declared, so a caller knows that declaring is what makes repair complete.
- **The start-up memory status is `dagda.store.memory_never_fits`** (the coordinator, 28 December); empty when no class is short.
- **The status names `control_missing` and `head_offers_deferred` are agreed**, with the status saying beside the count whether the inventory
  is complete (`control_missing_basis`) (the coordinator, 28 December).
- **GitHub's two merged pull request refs stay as they are** (the maintainer, through the coordinator, 28 December).
- **How the refill paces itself** (28 December, Dagda's own). It lists again only when the inventory or what CONTROL holds has
  changed, and spends at most a tenth of the time listing, so a store that gains constantly is not listed constantly. A step asks for
  16 objects at most and ends once it has taken 10 s, because a silent peer costs every object its part of the bound even when a
  later peer sends the copy. What nobody sends is asked for again after 1 s, doubling to five minutes, and at once when a member
  joins or leaves. It pays for the bytes that came and may go into debt. The count carries what it rests on
  (none, incomplete, complete), so a 0 from an unread head is never taken for nothing missing.
- **The CONTROL refill asks peers in turn under one deadline and pays by the bytes that came** (28 December, Dagda's own). Asking all at once sends the same object from every peer; charging an extent for each would hold small objects to two a second at the starting rate. The missing count is made outside repair's gates, so a cut-off or busy node still shows it.
### One CONTROL object goes out from the holder whose id is nearest its own by exclusive or (Dagda, 2026-12-28)
Not by `data_order`, as first planned: that weighs by DATA capacity, and a member that hosts no DATA has none though it holds CONTROL.
Every holder works out the same sender from the diffs alone, and no node is special.

### A CONTROL copy brings its claims in the same reply (2026-12-28, Dagda's; told to the coordinator)

- `control_object_reply` carries the sender's claims, recorded before the bytes are stored. It replaces the plan to ask
  `object_claims` with a class after the copy was stored. Reason: a second question leaves a copy with no claim, for ever, when the
  node stops or the peer goes between the two, and costs a round trip the reply already in hand makes needless.

### Late and reordered messages, and unclaimed puts (agreed with the coordinator, 2026-12-28)

- **A call's end travels as time left.** The receiver counts it from when its reader takes the frame off the socket and refuses the
  work once it has run out. Time in the kernel or in the sender's queue cannot be measured, so a sender treats a call that timed out as
  maybe done, never as not done, until its deadline plus the bound of its own send queue. Red test first, mended in 0.9.0. Reason: today
  the receiver waits by its own bound, up to 120 s, whatever the caller's deadline was.
  **No safety rests on this end; the check at the write gives it.** Reason (28 December): the waits before the handler reads the
  request have no bound, so a message of any age can still arrive. The end only makes late work rarer. Three red tests deliver a
  message after every bound: a claim after the free, a delete after a claimed put, a repeat after the record's end.
- **One round, "does anyone still need this", asked twice with watches,** for ending a delete's record and for freeing what was never
  claimed. Reason: a claim can pass from a member not yet asked to one that has already answered; both questions have that hole.
- **A put answered "stored" for a space carries its claim,** in place of a clock on each copy. Reason: no delete's clock ends a put's
  claim, so a late or reordered delete cannot take the copy; the end time alone does not close the reordered case. A put with no claim is
  not protected until a commit names the object, and the API says so where that put is declared. Red tests: late and reordered, each on a
  claimed and an unclaimed put.
- **Who puts without a claim today (read 28 December): everyone,** as the claimed form exists only from 0.9.0 (contract 10). None ends its
  own promise at "stored": each commits a record naming the object before it answers its own caller, or falls back.
  - *Moves to a claimed put, its owner waiting on 0.9.0:* Tir ML's checkpoints (tirml/trainer/dagda_checkpoints.cpp:155). The only
    caller that also deletes by itself (:224), so a chunk that goes and comes back in a later checkpoint is the race itself. Told; it is in their plan as a wait.
  - *Nearest to taking "stored" as durable:* Macha's torrent extents (src/torrent/torrent_manager.cpp:1296) are journalled as published
    long before the ingest names them. Safe by its fallback: a refused commit copies from staging (src/acquisition/ingest.cpp:2203-2229).
    A hold does not outlive a restart and the journal does, so a claimed put would not cover it.
    It stays as it is, on the coordinator's condition, met by reading: staging is kept until the commit stands. A job is completed only
    with every file committed (ingest.cpp:1426), only a completed, failed or cancelled job's staging is discarded (:1222, :1200, :1556),
    the state is persisted, and a start empties only `.trash`, where nothing but discarded payloads goes (:642).
  - *Stay, documented where the unclaimed put is declared. Put, then commit at once; a lost copy is a refused commit, or one copy short until repair:* Macha's file extents
    (src/filesystem/filesystem.cpp:427), media index and artwork (src/catalogue/catalogue.cpp:1640, :2265, :2279); Ilmarinen's pack and
    LFS pieces (ilmarinen/repo/pack_store.cpp:207); Lir's large retained payloads (lir/broker/retained.cpp:104); Mimir's checkpoints
    (mimir/cluster/dagda_checkpoint_store.cpp:95); Fintan's segments (fintan/store/dagda_store.cpp:81, :96); Epona's objects
    (epona/adapter/stored_objects.cpp:74, its callers not read).
  - *CONTROL, which has no claimed form on a peer:* Ilmarinen's indexes (pack_store.cpp:252), Macha's catalogue and namespace nodes
    (catalogue.cpp:1932, src/metadata/namespace_control_store.cpp:18, :30). A lost one is not refused today: the
    commit-over-a-missing-object fault, mended in 0.9.0.
  - *Dagda's own:* tree nodes are put under the commit's hold (dagda/heads/control_node_store.cpp:28); replayed nodes (:18) are not.
  - *None found:* Lugh, Hearth, Louhi, Manannan.
- **Every path that writes a claim on a member checks at the write,** `claim_placed` and the walk as well as the commit's repeat.

### 0.9.0's gate holds a joint upgrade run with Dannan (the coordinator, 2026-12-28)

**The item:** a cluster on the released lines takes a long mixed workload (puts, removes, a node lost and rejoined); every node
stops; Dannan 0.16.0 and Dagda 0.9.0 start on the old state; one operator founding act runs. Checked by what is read back: every
object equals the one last written, every removed name stays removed. Late: it waits for Dannan's founding over old stores and step 11.
Reason: parts proved one at a time do not prove the move of a real cluster's state.

**Agreed with the coordinator and Dannan (28 December).** Dannan's founding over old stores is unbuilt, so what is said of it is design:

- *Old side:* no released Dagda is built on Dannan 0.15, so two runs: Dagda 0.7.0 and 0.8.6, each as released, with its own Dannan, from
  the released packages. Dannan runs its own smaller one from 0.15.0, registers only.
- *Operator steps, each node stopped:* `dannan-custody ceiling` (exit 3: that node would refuse to stamp), then `dannan-custody upgrade`, once;
  with certificates a new CA, and a new certificate for each node from the public key it prints. Then ONE founding act. No way back
  once upgraded: each run starts from a kept copy of the old state directories. Dannan writes this in its guide; ours points at it.
- *Workload (ours):* a fixed seed; objects small and large, DATA and CONTROL; registers and head spaces; removes, and names written again after a
  remove. A record kept outside the cluster holds each name's last acknowledged write. A write whose answer was lost may read back as
  either value, and is counted apart. Spaces held only in memory are left out: they are exported and restored at the founding.
- *Case A:* the lost node rejoins and catches up before the stop.
- *Case B:* it is still behind at the stop; all nodes named and up. Founding from a current node and from the stale one gives the same data.
- *Case C:* the act run on the stale node with the others named but down does not complete; nothing is decided until they come.
- *Case D (the coordinator, 28 December; a test, by draft 3's "What local state cannot say"):* an object the released line stranded (never claimed on a node that holds it, named by no head) is freed after the upgrade within the grace, and nothing a head names is freed.
- *Case E:* the stale node named alone. As designed it goes through, its values marked "not known to be decided" and `set_reformed` raised; it must
  never look like a clean founding. Whether the act asks harder is Dannan's open question.
- *Case F (the coordinator, 28 December):* a head published over a missing object by the released line (a CONTROL object a value names, and a
  DATA object lost after its commit) is found by the check of draft 3's "Heads that name what nobody holds" and reported with its space, head and
  object, and a read of it fails by name. It is never silently served, and never freed or changed by the check.
- *Check (ours):* from every node, at once and again after collection has run past its grace; held copies against the configured count, not `wanted`; no
  missing CONTROL.
- *Check (Dannan's, a checker it supplies):* the same node id, seal root, settings and register values; from 0.14 a new node key and cluster id; one first
  record at generation 1 on every node, its members exactly those named; counters and stamps never backwards; removed registers stay removed;
  no loss mark in A and B; every old lease void.
- *Where:* real processes on a claimed Pi. Dannan supplies the act as a command. It is Dannan's step 9, after its step 5 and the model; no date.
- *Going back* belongs to the collection rethink's test 1, not to this run.

- **28 December, the coordinator:** repair of what nothing names (with the small-cluster case) and one owed lane for each peer are in 0.9.0. Reason: a write accepted on one node must be certain to be copied later, with no read and no host's help.
- **28 December, the maintainer through the coordinator:** "Finish their releases": 0.9.0 is finished as planned, without the forge's upgrade steps. Reason: the forge is gone; Dagda's other hosted systems still need the release.
- **27 December, the maintainer directly:** no more pushes to the forge, for good; GitHub only. Reason: the live forge is being decommissioned.
- **27 December, the coordinator:** a node whose memory can never hold a class's largest extent opens and serves; it logs an ERROR naming the class, the extent and the room, publishes it to the operator, and refuses that class's reads at once by name. Reason: a node that can serve the rest is not refused its start.

- **The closed puts travel with `accept_commit`, not `put_commit`** (Dagda's own, 2026-12-27; told to the coordinator the same evening). Every path that gives a peer a head ends in `accept_commit`; the replicator, repair and the majority offer push history and never send `put_commit`. It is still a commit's own message, as agreed: a history reply carries none. The receiver takes them only once it has accepted the head.
**The closed puts on the wire (the coordinator, 27 December, about 22:20Z): agreed.** Only a commit's own message carries the numbers beside its entry; history replies carry none, for their receiver asks the author. The authors' answer also carries what the member knows of other authors, or a new member could never learn what an author that has left had closed. Condition: that path has its own red test, the author gone and one member left that knows.

### A node with a missing DATA folder runs and says so (the coordinator, 2026-12-27, about 22:15Z; inside 0.9.0)

It runs and never creates the folder; it shows the operator an error with since-when; it refuses each durable put by name, as for
a disk that left; and it takes the folder up without a restart when it appears. Reason: a missing folder may be an unmounted disk,
so making it would write to the wrong device, and a node that refused to start would lose its other disks and its CONTROL store.

**How it is built (Dagda's own, `99967a9e`; the names are with the coordinator for a yes):** since-when is the time this process first
saw the disk in its state; a new reason does not move it, for the operator asks how long the disk has been away. It is not kept over a
restart. Any offline disk is an ERROR in the log, not only a missing folder. A put is `503 storage_unavailable` only with no disk online;
with one offline and the others full it stays `507 storage_full`. Disks are numbered by their place in the configuration.

### Copies are counted at the move, and the facts-file design stands (the maintainer and LDC, 2026-12-27, about 21:50Z)

The count of copies happens at the 0.9.0 move, before anything changes (the maintainer): the logs show no loss, and are no
count. LDC accepted the facts file's design, a peer's word on closed puts being taken only for a head already held; the 14
red cases; and the peer-order check. Reason for the rule on a peer's word: outside the head's hash, nothing proves it.

### Draft 3 of the collection rule agreed in direction (the coordinator, 2026-12-27 evening)

The note is `TODO/2026-12-27-collection-rethink.md`. Agreed: every claim that names its space has a shadow, one
ordinary claim in the ledger every release reads, under an origin no head's clock lists; release per space;
removal by claims alone. Reason: it answers the cause (a claim kept only in a second place) and an older build
then sees every claim and keeps more than needed, with no marker, refusal or tool. Rejected with reasons in the
note: marker plus a converting `--reverse` (safety by procedure); one ledger only (one sequence per origin, a
16 KiB record). Red tests first; the coordinator's five conditions (end of the note) before any product code.
Decided by the coordinator within the maintainer's words: the way back after a found-over is offered, as
preserved metadata that holds its own claims and ends by itself after the grace, a revert refused by name
after; scratch bytes under an older build go by that build's grace. The 0.9.0 number still needs the
maintainer's yes when the code is ready.

### The collection rule is reopened; what the new design must meet (the maintainer, 2026-12-27)

Rejected by the maintainer: holding all removal after a found-over until the operator says the cluster is not going back, and any way back whose safety rests on the operator's timing. Their word, relayed: "Old data needs to work and be safe. New data needs to be safe." Their own answer here on the width: "The whole collection rule".
The coordinator's four conditions, which stand on whatever replaces the design:
1. Old data: everything written before 0.9.0 opens and is served by 0.9.0 unchanged, and nothing in it can be freed while a head names it.
2. New data: no build, older or newer, can ever free an object a claim holds. An older build that opens a 0.9.0 state either refuses by name before it does anything, or sees every claim that holds an object; it never reads a named claim as no claim.
3. The store shrinks in ordinary running after the move. No hold that waits on an operator's word.
4. Going back, if offered at all, is safe by construction (for example `dagda-migrate --reverse` turning named claims into claims the old layout keeps), never by the operator's timing.
Directions the coordinator named to weigh: each named claim also written in a form older releases already honour (an older build then keeps more than needed, never less); or the marker moving at first open with a `--reverse` that converts.
Why: the earlier decision ("The state's marker", `TODO/2026-12-27-collection-rule.md`) made new data safe from an older build only by refusal, and made going back safe only by an operator's promise. That entry and "holding removal after a found-over" in step 11 are superseded; the text stays until the note replaces it.

### What an instant delete says of a claim that names its space (Dagda, 2026-12-27)

The delete's evidence goes on listing plain claims only, so `kept_by_claim` with none listed means a claim that names its space keeps it, and remove.h says so. Reason: a put's number given as a plain dot would be read by a caller as a sequence for its clock, which releases nothing. The wire is unchanged (its decoder takes `kept_by_claim` with no claims).

- **An owed copy keeps its put's claim, one debt for each claim** (27 December). Why: a member brought the bytes alone would hold an object that nothing there keeps, while the put is still open. The form, and what ends such a debt when
  its number is closed, are in the collection-rule file. Not merged into the newest number for an object: an older put can still be open when a newer one is given up.
- **A claimed probe or question checks the asker's scope** (27 December), as a put does, since it writes a claim. A put this node aims at itself with a claim through `put_on` answers false; it does not store without the claim. The probe's
  claim waits for no delete under way: an id closed or being deleted is answered as not held, and the writer puts it again.
- **A CONTROL object's put claim travels with the question, not with the bytes** (27 December). An offer asks each peer what it lacks (`have_control_objects`) and sends only that, so a claim in the put message would leave every copy already there unclaimed. The question carries the put's claim; the peer claims every id asked about, held or not, a batch under
  one sync, and then answers what it lacks (once the claim stands no delete can begin, so the answer holds). One round trip, as today. A closed number is refused by name for the whole question. The node's own copies are claimed first in the offer, and only then looked for: one a delete took between its store and the offer is "not held here", and is put again.
  Under a claim, a peer that did not answer the question is sent nothing and is not counted: bytes there would stand unclaimed. A peer with a delete under way on one of the ids answers busy at once, as `retain_objects` does (it holds a CONTROL slot), and is named given up and owed; the node's own claim waits to the caller's deadline. The debt of such an offer must carry the claim: with the owed copies' slice.
- **A deferred put's claim is synced by the barrier's two callers, before they wait for the bytes** (2026-12-27, 18:20Z; replaces the same evening's first answer, a sync inside `DurabilityDomain`'s round, and the earlier "by the pool"). `StorageServer`'s barrier handler and the writer's own barrier in
  `DistributedStore` call `ClaimStore::sync_claims()`, then `StoragePool::durability_barrier`. A put is evidence only once its barrier answered, and its claim was appended before its put was answered, so the sync covers it, whichever generation the ticket names. `durability_covered` is read in one place, the hint in
  the put's reply that saves the writer its barrier: under a claim the hint is given only when no claim is unsynced (`claims_synced()`), else the writer sends its barrier.
  Why not in the round: `StoragePool` takes a disk offline on anything a put or a barrier throws, and the round serves every waiter, so one fault of the state disk would fail puts that have no unsynced claim and drop the DATA disks one after another. Outside the pool it fails that barrier alone, by name. Why it is
  enough: a loose object put again hands out the generation of its first write, or 0 (`put_impl`, `renew_locked`), which a sync tied to generations would have missed. The renewed time of a loose object still has no barrier; the claim is what keeps the object, as stage 1's condition says.
  The ledger's half: `retain_named` told to leave its frames unsynced; `sync_claims()` does nothing when none are. `SealedJournal` drops every frame since its last good sync when any append or sync fails, while the tries in memory still hold the claims: it must say that it did (only it knows), and the store then owes a
  checkpoint, which `sync_claims()` tries to save, throwing until one is. A good synced append by anything else covers the earlier frames (one file). Only a deferred put leaves its claim unsynced.
  As it is to be written (18:15Z): `SealedJournal::losses()` counts the times accepted frames were dropped (in `give_up_unsynced`, only when the file held more than the last good sync covered). `RetentionStore` notes that count when it first leaves a claim unsynced (a second unsynced claim must not note it afresh); `sync_claims()`: no claim unsynced,
  nothing; count unchanged, `_journal.sync()`; count moved, `checkpoint_locked()`. The note is cleared by either, and in `checkpoint_locked()` once the four tries are saved. **A `retain_named` that syncs must settle earlier unsynced claims first, even when it writes no frame of its own**: else an immediate put of a claim held only in
  memory finds it held, writes nothing and is counted as durable (its own red test). `RetentionStore` takes a trailing `JournalSync` as it takes `JournalRead`, for the tests. Interface: `retain_named_deferred(class, claims)` beside `retain_named`, as the pool has `put_deferred`; `sync_claims()`; `claims_synced() const`; `claim_put` takes `deferred`.
  The writer's own barrier (`DistributedStore`, the loop over the places on `_self`) syncs the claims in a step of its own BEFORE its `try`: that `catch` re-derives the copy from the disk and acknowledges it, which would call a claim that is not durable good. A failed claims sync leaves the copy pending ("awaiting barrier"), as a peer's 500 does.
  Red tree: the interface with the fault in it (left unsynced, nothing settles it), so each test fails on the hole it names.
  The claims' journal sync is a port of the node (`NodeOptions::claims_sync`, fsync by default, beside `file_identity`), so a case can fail it on one node and see the barrier fail by name with no DATA disk taken offline; `claim_put`'s `deferred` is its last parameter, false unless said. `ClaimStore` has one
  implementation, and its tests' cluster builds it through node.cpp:488, so the failing sync is tested on the ledger and, in the store tests, only the order (synced once the barrier answered, no covered hint before) unless the cluster fixture is given a way to hand the sync in.
- **A put's claim is first made durable by its own sync, then by the barrier's** (27 December). The holder's claim lands first with `retain_named`, durable before the bytes, for a deferred put too: right from the start, at a state-device sync a put. The slice after it moves the deferred put's sync to the barrier's callers (see the decision below)
  (one a flush), red tests first. Both are in 0.9.0; the first is not released without the second.
- **A holder writes a put's claim before the put's bytes (2026-12-27, Dagda's; built, not run; where the claims are synced is replaced by the decision above on the barrier's two callers).** Claim first: once it stands no delete can pass its check, where bytes first would leave
  a gap. The claims guard is never held across the DATA device; a put that meets a delete in progress waits for its mark to go, within the call's own end. A deferred put's claim is appended unsynced and synced before any DATA generation
  is made durable, not in the barrier's handler: another caller's flush can cover the generation first. Reason for not syncing each: one state-device sync an extent.

- **2026-12-27: 0.9.0 is only the plan's name for the release that carries the collection rule's stages 1 and 2 (the coordinator).**
  The version number itself (CMake, tags) is not changed until the release is ready to stage and the maintainer's yes has
  come through the coordinator. Reason: versions wait for a fresh yes.

- **A commit is told what it closes by its caller, not by the owner's mutation (27 December):** the hold is the caller's, and an owner's mutation knows nothing of it. A hold is the commit's alone when the commit's own share is the only one left.
  A merge never raises its own author's closed puts: two nodes merging the same heads must make the same commit.

- **`--reverse` is refused too for put numbers and closed puts (2026-12-27, Dagda's; code `cb7c394d`, not run; accepted by the coordinator).** Macha's reader refuses an author file that goes on past what it knows, and would call a record whose hash covers closed puts
  damaged. Found in the author file, the checkpoint, the history, the journal and the cache seed while the run is planned, so before any write. The upgrade guide says such a state goes back only as the copy made before it moved forward.

- **Put numbers (27 December, stage 2):** a put number is unique by the author's file alone, so giving one does not ask whether the standing head lacks an accepted mutation (the next mutation still does, and leaves the author): a hold opened beside a
  commit would else leave its author for nothing. It does ask for the broken-chain mark, for a restore shown by a head, and for an author a head shows left for ever. This narrows point 4 of the design. Numbers are reserved 1,024 at a time. The author's
  file gains its tail only once a number was given.

- **`--reverse` is refused where a named claim stands or is remembered (2026-12-27, Dagda's; code `d88a2680`, not run).** Layout v18 and Macha's binary have no place for a claim naming its space: taken back, those claims would be hidden or lost and
  their objects collected. The refusal comes before the first write and says so by name; a store with no named trie goes back as today. A manifest's named claims are a section kind of their own, so a manifest already written stays readable
  and an older reader refuses the new kind instead of passing it over.
- **`--reverse` is refused too where an object's put-again time is on record (2026-12-27, Dagda's; code `d88a2680`, not run).** The store as extracted from Macha reads a claims record to its end and throws on the trailing time, and
  throws on journal operation 4, so it would not open the ledger. This fault was there before the named claims. Refused by name before the first write, as for a named claim, not dropped: a state that has run contract 10 has named
  claims in any case, so dropping the time would let nothing more go back. Shown from the extracted code, not from a run of Macha's binary.
- **Going back leaves the marker `retention/ledger` as it is (2026-12-27).** The extracted reader asks only whether the file exists, never what it says, and a rewrite to "1" would read as a difference in the comparison there and back.
- **The named claims in the ledger, as coded (2026-12-27).** The key is 16 bytes of the object's id, 8 of the space's hash and 8 of the kind and author's; claims whose keys agree share a list of at most 202, refused before it is
  journalled. A release remembers only the authors whose claim it took, because the mark names every author of the space and a memory of them all would grow for nothing; it journals only the part of the mark it used. A prune works on
  each claim, and an object counts as unclaimed only when neither trie claims it. Replay depends on each trie alone, so a stop between their saves loses nothing. The marker says "2", written last; an older ledger is upgraded at its first
  open, and a missing trie is refused, never read as empty. `release_unreferenced` reads the plain claims only until stage 3.
- **When a deferred claim counts as durable, as coded (2026-12-27).** The ledger notes the journal's count of given-up frames when the first deferred claim is made. A sync of the log settles the claims only while that count has not moved; if it has, the four tries are saved instead,
  because the claim is then in memory alone and no sync brings it back. A failure leaves them owed, so the next barrier tries again. A put at once settles them too, since a claim it finds already held may be one of them. The count can move for a frame no claim needed: that costs one
  checkpoint, never a claim.
- **A disk's place in the online count moves with the disk, under its lock (2026-12-27).** A stored count lagged a failure, so a write could count a disk that had gone.

- **A claim that names its space is a record of its own (2026-12-27).** One record per (object, space, kind, author), in a trie beside today's. A list inside the object's record would meet the trie's 16 KiB
  bound at about 200 spaces and fail the next space's commit, a limit from our internals. Today's tries are kept for claims with no space, so an older ledger is read as it is.

- **A delta's closed puts, where they cannot be told (2026-12-27).** An entry whose primary parent is not here, or whose change names more than 65,536 authors, goes as a whole body rather than failing the
  commit: a whole body always stands alone. A record's closed puts of 0 make it invalid, not only its encoding.

- **The put numbers an author has closed are a field of Dagda's own record, `closed_puts` (2026-12-27; the coordinator refused a second clock entry).** One number for each hold. Reason: the clock keeps one meaning and all its 65,536
  writers, and Dagda writes and joins the field itself, so no host's codec or `advance_clock` changes. Beside a delta it holds only what differs from the parent's, an author at 0 being one that was dropped: "only what was raised" could not say that R17
  dropped one, and the hash would then not hold. The replica's old journal frames, which nothing writes any more, do not carry it.
- **A put names its space by the hold (2026-12-27, Dagda's, under LDC's ruling that a put naming no space is refused).** `heads::OperationHold` is already one space's,
  is taken before the put and goes to the commit, so a second handle for each object, and a space id that could disagree with the hold, are not needed. One hold serves every put of a commit.

- **The collection rule is draft 2 (the maintainer through LDC, 2026-12-27): "Use the new design"; it replaces "Two lists agree".** And "Accept, shown to operator", of its three costs: an
  absent member holds back the sooner way; the put claims of a writer that does not return stay until the rest have answered or it is retired; an unreadable space holds back only what was
  used since its T. **Each is shown to the operator with since when and how many bytes.** The coordinator's conditions, accepted by both: a put naming no space is refused, scratch bytes by the named field `grace_only`; a space founded
  here does not hold the node (one founded over an existing store does, until its first complete list); the renewals' cost is
  measured; every draft 1 test stays. The conditions in full: the end of `TODO/2026-12-27-collection-rule.md`.

- **Pushed, 2026-12-27, about 02:26Z, by the maintainer's choice in this session ("Hold back the six"):** every branch and tag to git.tomcully.com; every one to GitHub, which is public,
  except feature/register-gc, audit-bugs, caught-up, lease-release, no-advert-loop and no-polls, whose notes hold machine names or a private address. **Those six never go to GitHub as they are**, by a plain push or a wildcard.
  Checked with ls-remote on both: all the same but local `develop`, which is only behind, and first-commit-bound, which went as `feature/first-commit-bound-local-20261226`.

- **Slow peer answers get a counter a host can read (LDC, from Ilmarinen's limit warnings, 2026-12-27):** for each peer, with the bound passed; today they are only logged. It goes with the
  collection rule's operator figures, after the rule itself, its test first.

### The rewritten history went out with one case failing (the maintainer, asked directly in this session, 2026-12-27)
"Push now (Recommended)", told of `StoreRepair.ACopyThatAReadOrTheRestorerBringsKeepsItsClasses`: the original files compile to a byte-identical test binary, so the rewrite did not cause it. The yes was for that one
push to GitHub; it is no standing leave to force, and it does not cover the forge.

### Device admission has one time over the credit and the slot, and it is required (Dagda, 2026-12-26)
Contract 10's `Devices::admit_data` always takes a wait, fixed once at the call: the device slot gets what the credit left of it. `Objects::cache_local` takes a deadline.
Why: "All calls are bounded as per the laws" (the maintainer), and a wait counted twice, or re-armed by any release, is no bound.

### A version kept out of a space is shown beside the key, never among its versions (Dagda, 2026-12-26)
4g 4.10 puts the marks `late` and `clock_out_of_bounds` on each version of a keep-both key at a read. The marked versions are in no head but in this node's batch of
late data, so contract 10 gives them in a list of their own. Why: a host's merge must give the same bytes on every node, and a mark on a version in the head would depend
on what each node had met. A host writes what it wants of them as an ordinary commit.

### An answer to late data names the revision it was given to (Dagda, 2026-12-26)
As Dannan's hand-over does. Why: a second former member may bring a value after the host has read the batch, and answering it unseen would drop that value.

### Only reads and writes can be ended early (Dagda, 2026-12-26; LDC's question)
`WriteOptions::cancelled` and `ReadOptions::cancelled` end one write, read, `hydrate` or `ensure_local`: a running one looks at least every 20 ms, a queued one never begins. The other
calls have only their deadline, and it is enough: their work is bounded, and they hold nothing of the caller's while they wait.

### A founding act asks a voting member to agree the table (Dagda, 2026-12-26)
The act may run on any node, but Dannan takes proposals only from a space's own nodes. So a node that does not serve the space asks the members that vote, one after another, each given
its share of the time left. Refusing the act on such a node was the other way; it would make some nodes special and break the act's own promise ("on any node"). Code `c8c5e9f4e`, not run.

### A blocking call keeps a tenth of its deadline for answering (Dagda, 2026-12-26)
The blocking forms waited 5 s past the caller's figure for the completion. Without the margin alone, each timeout would race its own answer and lose the evidence
(`settled`, `why`). So the operation inside is given the deadline less a tenth, 500 ms at most, as a commit's own work already is (`bounded`), and the call ends at the
caller's figure whatever has arrived. With nothing arrived, evidence that has a `why` says that the deadline passed, unsettled; the few without one throw, as they did.

### A member with no state to ask does not answer for the sooner removal (Dagda, 2026-12-26)
A node with no owner and no space open yet (`InventoryCurrency::by_claims`) may hold on disk a head it has not opened, so its claims alone do not show that nothing there names
the object. It gives no answer, and the object waits the 30 days. It holds back collection only.

### The question before a sooner removal is asked of one peer at a time (Dagda, 2026-12-26)
The first that does not answer ends it, so a silent member costs one deadline and not one for each peer, and the collector's pass is held no longer than that.

### When a CONTROL object was put again is kept as a time, and nothing clears it (Dagda, 2026-12-26)
It lives in the object's claims record, so it goes with it and no list grows. Why a time and not a flag the next claim clears: a late claim
of an unrelated commit would clear the flag while the host is still staging. The cost: content put twice and then replaced waits the whole grace from its
last put. CONTROL only, since only CONTROL goes sooner.

### A commit keeps a share of its caller's hold (Dagda, 2026-12-26)
The hold is an argument of the mutation, kept by the job that runs it, and not left to what the caller's own function captures. Why: a
caller answered at its deadline drops its hold while the commit may still land, and a head must never name an object that is gone.
Only the caller adds to a hold; the commit reads nothing from it.

### A member answers for its own authors only, and is asked while one is unknown (Dagda, 2026-12-26)
A node asked of a space answers with the authors its own record says it made, and the node id one replaced; it does not pass on what it
learnt of others. An id any member calls a node's is never released under, whatever else is said. Why: only the maker's record tells a
random author from a node id, and hearsay would outlive its correction. The cost: garbage of a member gone for good before it was
ever asked stays, to be documented; what was once answered is kept over restarts.

### What a declared head names beside its tree is the owner's to list in full (Dagda, 2026-12-26)

`HeadFields::named_data` and `named_control` are read by the provider and kept; the codec is their only source. Why: the collector
cannot find them in a head it does not understand, and without them declaring a space would free what its heads name (a retirement
batch, for one). Whether the mutation refuses a claim on an object the next head does not list is open (see "Resume here").

### The spaces have a CONTROL epoch of their own, moved by time as well (Dagda, 2026-12-26)
Any open register or declared space gives one, and it moves with the heads' stamp and after each retry window. Why: the sweep needs a
later epoch than the first sighting, so one that moved only with the heads would keep a quiet space's garbage for ever. Register
spaces are included because their replaced tree nodes otherwise grow without removal. With no owner the sweep takes only
CONTROL a claim was released for here, because nothing else says that an object is not a host's own.

### One provider answers for register and declared spaces (Dagda, 2026-12-26)
`RegisterReachability` is widened, in place of a second provider beside it. Why: the stamp, the release head, the lowest clock across
spaces and the kept author proofs are the same for both, and two would each have to withhold what the other lists. A peer's
author in a declared space is proven by that member's own answer, because a value of an owner's own names no writer; until the
answer exists only this node's own claims are released.

### Whether a value says all is read from its record, not asked of the typed value (Dagda, 2026-12-26)
`TreeRecordShape::says_all`, true unless a codec sets it. Why: a space holds only the untyped `TreeShape`, and what matters is what
the stored bytes can say, also for a value an older build wrote. Where each refusal stands is in the reachability design.

### How a hold is made (2026-12-26, mine, from reading `object_lock.h`, `collector.cpp` and `control_node_store.cpp`)
- `Holds` is one per node; `Hold` is an operation's own object, ended by its destructor. An id is added under its claim stripe, the one
  a delete checks and marks under, so a delete sees the hold or the hold sees the delete's mark.
- `Hold::add` gives back the ids a delete had marked already. The caller writes or fetches such an object again and does not ask
  `has`, which can still say yes for a moment: the write renews its age, and the unlink checks the age once more.
- Both sweeps ask it beside the claims, and forget a held object's sighting, so its whole wait starts when the hold ends.
- What the opened head names is not added id by id, which would be a walk of the space at every open: the hold pins that head, and
  the provider's inventory counts a pinned head among the standing ones.

### The administrators' store port: Dagda can keep it (2026-12-26, to Dannan; from reading, nothing written or run)
Dannan's `UserStore` at 672bb599 is accepted. The adapter's space: later write wins, markers kept for good, `tombstone_wins`, a
majority asked of its commits. So it needs step 7 only, not step 6's delete rule.
- Removed keys: the adapter walks the whole map at one head, as `list` gives live keys only.
- `behind` is false only when `caught_up` holds and `CaughtUp::behind` is empty: with a majority asked, `caught_up` alone can hold
  while a member in reach is ahead. It is read from the kept standing; no node is asked.
- `MutationSettled::short_of_majority` is "made, short"; `may_land` is `timed_out`.
All five points below were taken by Dannan (21:41Z, on feature/user-store, not compiled there; it sends the commit once on develop):
`UsersChanged::not_here` names those removes, `max_user_value` is 64 KiB and `max_user_key` 256 bytes, over either is `invalid`, and
the watch must be told when `behind` changes. The store port's three answers are in Dannan's `cluster/store.h` on its develop (d232faf5).
Asked of Dannan: name the removes that found nothing (on a node behind, the entry may still arrive and stand); say what `spread` is
when nothing changed (proposed 0 of 0); accept a majority as the spread sought, so a member down costs no change its whole
deadline; bound a value at 64 KiB (`RegisterMap::value_max_bytes`); say that the watch may be told when `behind` alone changes.

### Where a node stands in a space is told space by space (Dagda, 2026-12-26)
`arrived`, `not_behind`, `holders_reached`, `caught_up` and `may_decide`, as the design's section 5 has them, are the header's `SpaceStanding`. Why: a
member back in reach is not thereby caught up, and a host that finds nothing must tell "ask again" from "not found".
LDC accepted it with two conditions of its own: a test in Dagda, red first, that a read on a space not yet arrived never returns a plain empty that looks like "not found";
and the list of the other read answers that carry the standing goes to LDC before any of it is built.

### The administrators' adapter is in the one release; collection is continuous (through LDC, 2026-12-26)
"Include them" (the maintainer): Dannan's admin kit, page base and `UserStore` are in the one release, so the adapter (entry 135)
is too, after step 7 as before. LDC: collection running "continuously, in bounded pieces" is an explicit tested property of step 7,
because CONTROL is compacted only at the end of a completed round today, and a forge that is never quiet completes few.
Confirmed by LDC the same evening, on the maintainer's ruling: "every member" means every member that answered or was retired;
it holds back collection only, never a write. Test 12's six cases are accepted, the compaction mend inside them.

### One release, and it waits for the shares (the maintainer through LDC, 2026-12-26)
"Keep one release" and "Keep the wait". I had proposed a forge-only release of the merged base plus step 7, without (g5); both
were declined. So the whole line is forge work, in the plan's order.

### Who is asked before a sooner removal (Dagda, 2026-12-26; told to Dannan and LDC)
Everyone in `Nodes::members()` and every active peer. Each answers with the members it counts; one that names a member not asked
stops the removal, as the space founding does. Silence, an error or a build that does not know the question is no answer. Why: each
node keeps its own roster file, and a short one would let an unasked member be taken for retired. So step 7 stands on today's
roster and does not wait for Dannan's served list. Left open, to be documented: a member no answering member knows.

### Replaced before the space was declared: the window, by the landed commit's claim (LDC, 2026-12-26: "accepted (MINE), test it red first")
Reworded the same evening, LDC accepting: "only where every standing head's clock covers the claim, under an author proven to be
that space's own; else 30 days". A claim is written before its commit lands and a clock is one number per author, so it can prove a
commit settled, never landed; a commit that can never land is named by nothing, so freeing its object gives no wrong read. Why: the forge's dead
indexes were all replaced before any declaration.

- **2026-12-26, about 23:35Z (LDC): how contract 10 meets what is older.** A host built against an older contract is refused by name at its start,
  tested red first (`check_version` serves older ones today and context_test.cpp:47-67 expects it: a changed expectation, with the bump). No rolling
  upgrade from the live line (round fourteen; LDC withdrew its condition). The gate has instead: (a) a live-line node meeting a new one is refused at the
  handshake, the reason logged on both sides, never half-joined; (b) found-over on a copy of the live data, every node together. Rolling upgrades
  after 0.9.0 are a later requirement. Also accepted: the founding act asking voting members in turn within one deadline; the stop order's new
  "stop space-founding"; reads and writes alone have a cancel flag.
- **The sweep under constant commits (E (i)), ruled by the maintainer through LDC, 2026-12-26, about 23:47Z: "Two lists agree".** The pass that built an inventory
  may remove an object only if the inventory before it also found it unreferenced, its grace has run, nothing claims it, and no head has moved since the build;
  otherwise as before. Forced races, red first, each keeping the object: a reference to an old object appears between the two inventories; a head moves during the
  pass; a claim arrives after the build. Why: with a commit before every pass, every pass rebuilds, and nothing was ever swept.
- **The queue on the Pis (the maintainer through LDC, 2026-12-26, "Give ForestQuest priority please"):** Forest Quest, Ilmarinen, Dannan, Dagda, then the rest. A claim asked to
  yield to one before it yields at the end of the step in hand.
- **2026-12-26: holders of one object learn each other's classes from the survey's diff, and no node is asked whether it can** (this
  session). Reason: found-over is every node or none, so no cluster holds a node that records no classes. If that ever
  changes, a node that cannot must be left out, or its records would read as "of the stored kind's class".
- **A running reader's or writer's hold counts as a reference in a member's answer (2026-12-26, Dagda's, on Ilmarinen's facts).**
  A clone reads for up to 6 h and cannot retry once bytes went out; a push names its objects up to 1 h after it put them. The
  sooner collection asks each member whether it holds a reference, so the hold is part of that answer; without it the ruling's
  condition would be met while an operation still used the object. In memory, one node's, no round trip.
- **A space's declaration is the head's state; the option is only what the build can do (2026-12-26, Dagda's, on Ilmarinen's question).**
  Otherwise no cluster could be turned on without stopping every node at once.
- **Superseded CONTROL objects go sooner than the grace (the maintainer through LDC, 2026-12-26): "Sooner, as proposed".**
  Both must hold: a commit replaced or removed the value that named the object, and every member has answered that it holds no
  reference or was retired. Then only the collector's retry window. Never named, or any member unheard: the 30-day grace.
  LDC's condition, part of it: a reader holding an older value past the window gets a named "gone, read again" answer and
  retries, never a wrong result. Why: the grace stands in for what is not known, and here both things are known.
- **A copy promoted from the cache is of unknown class once the cache ever took one that said a class (2026-12-26, Dagda's).**
  The cache keeps bytes only. Taking such a copy for one of its stored kind's class would let repair drop copies a
  class asked for; unknown is copied as wanted and never removed. So before the first such copy goes in, the cache makes one file
  durable beside its blocks, `classed`. This replaces the marker of every backend's held ledger, decided earlier the same day:
  a disk replaced has a new ledger with no marker while the cached copies are still there, and the cache's own file lasts exactly
  as long as they do, with no new call through the pool and the local store. A class record for each cached block was not
  chosen: a second record to keep in step, for copies whose classes any holder can say.
- **An object's class is the held ledger's value, not a field of its disk record (2026-12-26, Dagda's, proposed; no code yet).**
  The disk records have no spare field and the move to layout v20 is its own step after the founding. The held ledger has a
  value for each object, is synced with the put and is what repair compares between nodes, so nothing new is synced
  or sent; a journal of marks was considered and dropped for those reasons.
- **A final "not found" takes two rounds and every member's own claims (2026-12-26, Dagda's, from the code).** One round
  of "absent" is fooled by a copy that moves between members during the read, and by an answer older than a reader that
  joined a fetch in flight. "Named" means a claim on any member that was heard, not only this node's, because the header
  says final `none` means no member holds a reference. Only the classed calls pay for the second round, and only when
  nothing is found.
- **Administrators go in a new register space where the old one has other options (2026-12-26, answered to LDC for
  Manannan, for all five takers).** A space's tombstone policy and `tombstone_wins` are fixed at its founding: another
  form is refused at open, empty or not, and the reform moves only the concurrent-write rule. Expiring entries are
  allowed under `TombstonePolicy::never`. An administrator carried over takes an id derived from the old record, put
  expecting the key absent, so two nodes make one and a removal stands.

- **No answer from a member is neither "holds it" nor "lacks it" (2026-12-26).** The owed pass and prompt replication
  send it nothing and ask again; a refusal counts as no answer. A write's own ticket is the exception, by design: it
  brings a member it found dead its copy on return without asking, since the member missed that very write.

- **`CoveringRead::stands_now` (2026-12-26, Aonbharr's ask through LDC).** Whether the entry asked after is the key's
  whole entry now, judged at the same head; false by default. A flag rather than a promise that two versions are
  byte-equal exactly when they name one entry, which would fix the version's form for good.
- **A for-good marker is left by an explicit remove only, never by an expiry, and only in a space that asks for it
  (2026-12-26, answered to LDC for Manannan, by reading `heads/register_map.h`).** The policy is the whole space's: a
  record in it that is removed leaves its marker for good and its key is never written again, whatever the record is.
  Records to be removed or whose keys are reused go in another space.

- **Removing an administrator is FINAL (the maintainer through LDC, 2026-12-26, 18:05Z).** One record per administrator
  under a random id; a removal beats any later edit of that id; adding the person again makes a new id; other edits
  stay later write wins. Dagda's shape for it: `tombstone_wins` with `TombstonePolicy::never`, which exist. Markers are
  kept for good because one dropped at 30 days would let a longer-absent node bring the person back; the growth is one
  small record per administrator removed.
- **The found-over's kept copy: Macha's three conditions accepted (2026-12-26; by reading, nothing run; step 11).**
  (1) While the copy exists a node frees no object its kept ledgers name, by collection, delete or repair's drop,
  from the act on; kept ledgers that cannot be read free nothing; objects written since are collected as usual; status
  shows the bytes held and an operator ends the copy. NOT BUILT, tests first. (2) Room checked first and refused by
  name before anything is written; copied, flushed, read back against the source before the new build opens the store;
  Macha's files in the same copy. (3) No number twice: the revert puts an empty `author-chain-broken` in each
  directory under `heads/` before the old build starts; read at both tags (0.5.0 `heads/replica.cpp:423`, 0.6.1
  `:425`), each takes a new random author from one. The host's own counters are the host's. Object seals draw random
  nonces, so a restored copy repeats none (`store/sealing.h:50`).
- **A brought write below the frontier beside an OLDER held write: "the cluster never saw it" is right in the ordinary
  later-write-wins case, wrong in three (answered to LDC for Lir, 2026-12-26).** (a) the older write was itself put
  back with `below_frontier_too`; (b) the set was re-formed with a loss or restored from an older copy; (c) a keep-both
  space, judged by what the head has incorporated. It rests on every new write being stamped above the dropped
  frontier, a slow clock included: STEP 6 MUST TEST THAT.
- **A removed key and one never held (Ilmarinen, 2026-12-26):** `EntryVersions::read` answers the first with its
  `tombstone` flag and a named version while the marker lives, the second with no value and an unnamed version; after
  the marker's drop they are alike. No change to the header needed.
- **Nothing is built on 4.7 until Dannan writes again (Dannan, 2026-12-26).** Its model breaks at the accept at the
  ballot floor (mend found) and in three deeper traces being read. Holds step 12 only.

- **An entry's version answers one of three, and the default proves nothing (Dagda, 2026-12-26, entry 115; declared in
  the header's third revision, for the hosts' reading).** `cannot_say` is the zero value; a key with neither value nor
  marker is `cannot_say`; the version is opaque, bounded, and of the key's whole entry. A keep-both space is judged by
  what the head has incorporated, never by which write is later. Reason: a claim freed wrongly gives one name to two
  owners, while a claim kept too long is only an operator's act.
- **A whole brought head is merged only by the space's own merge, and refused below the dropped frontier unless the
  host says so (the same revision).** Reason: a host whose space is not a register map cannot choose key by key, and
  nothing may be merged blind.

- **Removing an administrator or a token also writes an ordinary record that its setting is stopped** (4g's entry 135, 3.8;
  LDC, 2026-12-26), in the same change, keyed by kind and name or hash, with no founding id; a node reads it before its
  own setting grants anything. For Dagda's adapter: one commit carries both keys. It also withdraws the ask for a
  removal marker on a key never written.
- **The administrators' store adapter has five takers** (LDC, 2026-12-26: Lir, Kvasir, Mimir, Ilmarinen, Manannan), so
  it is built after step 6: one record per administrator under a random id, with room for a removal marker.
  Break-glass stays local to each node and outside it.

- **The header's third revision is accepted by LDC, and Lir's administrators live in a merged space, later write
  wins (LDC, 2026-12-26).** Dannan extends `UserStore` in its kit; Dagda's adapter for it comes after step 6, on three
  conditions: the interface is Dannan's, at least two hosts use it, and it holds no policy.

- **A revert is not set-aside by rename alone; the metadata is preserved whole at the act (Dagda's proposal,
  2026-12-26, from reading 0.5.0 and the base; nothing run; for LDC).** Reason: custody is rewritten in a form the old
  build cannot read, and journals, tries and packs are appended in place, so what is newer than a point in them cannot
  be renamed away. Objects are still never copied. Corrects the found-over section of Dagda's half.

- **Dagda's decided spaces do not need the engine to tell "never written" from "removed" (2026-12-26, answered to
  Dannan).** Reason: the register condition `absent()` already answers both alike; the one case that tells them
  apart, `tombstone_wins` with tombstones kept for good, never removes its tombstone, so on Dannan's engine it is a
  value Dagda writes that says "removed", not an engine removal; `at(version)` after a dropped removal is refused
  with nothing found, as after a sweep today. So a decided space uses the engine's removal only where a swept
  tombstone is acceptable, and a kept value everywhere else. Binds step 10.

- **A removal record is offered with who has been seen to hold it; holding and standing past are judged by ballot
  (2026-12-26, from the read of 4g's fourth pass; Dannan's final words decide the draft, its model runs first).**
  Withdrawn, Dagda's own: "a restart only delays the drop" and "where the record is dropped everywhere the offer is
  refused". Reasons: (1) with three members, a holder that restarts after the other two dropped makes the record go
  round for ever, each taker starting with no one seen and each dropped member taking it again; offering the record
  together with the members its holder has seen hold it, the taker counting them, ends it, and is sound because
  holding only moves forward. (2) "Holds" is the record at the decided ballot or above (an offer whole), "stands
  past" is something accepted at a higher ballot; a lower-ballot copy or an offer not yet whole is not counted:
  ballot is what only moves forward at a member, count is not. (3) "Dropped everywhere" needs every member (rule 6);
  a member refuses where none it reaches holds the record and the proposer reads again from the half it reaches.
  NOT settled: whether "nothing held" may be one kind for a member that never held and one that dropped the record;
  left to Dannan's model with that case as a deliberate break. Binds step 10.

- **A removal's record is dropped only when every member of the formation holds the removal or stands past it at
  that key, or at an opening; the floors count for nothing in the drop (2026-12-26; withdraws Dagda's own sentence
  "or stands at both floors covering it", which draft 4g had taken).** Reason: both floors are one for the set, so
  another key's dropped record raises them; a member holding nothing at the key with floors covering it may next
  take the removed value from a member behind (P2 must allow that, a value never removed may lie below a set's
  floors), and once the others have counted it and dropped the record the removed value stands again (schedule in
  `build/scratch/4g-check.md`, entry 35). "Holds" and "stands past" only move forward; "holds nothing" does not. A
  member once seen to hold the removal counts from then on; which members were seen is kept in memory, and a restart
  only delays the drop. So the telling must reach a member that holds nothing: removal records are compared beside
  the summaries by their own digest, not found through a difference of summaries. Sent to Dannan as an objection;
  Dannan's words decide the draft. Binds step 10.

### A brought decided value carries the ballot it is read at (Mimir's ask, 4g entry 134; 2026-12-26)

Two former members may each bring a value of one key at one version, one of them never decided. The hand-over orders
them: later formation first, then higher ballot. The ballot is the one the register is READ at, the opening's mark
applied, not the stored one: a register not written since an opening keeps its old stored ballot, and by that a leftover
one member alone accepted would go before an acknowledged value (Dannan agreed; it is in entry 134. Reasoned by
both, checked by no run: the model covers no hand-over, and an offer over several keys waits for the 4.7 model). So the rebind keeps the old formation's mark with the spaces it sets aside. The first in the order may have
been decided; it is no proof. Dagda's part: the header's fourth revision gives each brought decided value its founding,
formation, version, ballot and whether it is known decided, and says when another node's value stands before it; served
with step 9. The accepted ballot is already on disk for every name (`durable_store.cpp`, `encode`).

### A register space founded by a released Dagda is later-write-wins (answered to LDC for every host, 2026-12-26)

`RegisterForm` at 0.8.2 and 0.8.6 has no concurrent rule, so nothing is recorded, and a head without the rule is read as
`later_write_wins`; keep-both first ships in 0.9.0. A host declares `later_write_wins` by name on such a space, the rest
of the form as it was: 0.9.0's defaults serve the old space the same way but FOUND a new one keep-both, so without the
name an upgraded cluster and a new one differ. A space founded on defaults by an unreleased build of the 0.9.0 line is
keep-both, is refused as `later_write_wins`, and must be founded again. From reading; the old-head cases were not run for it.

### The 4f line is 0.9.0, the one release (the maintainer through LDC, 2026-12-26)

"4f line replaces them": there is no separate Dagda 0.9.0 or Dannan 0.16.0 before the cluster design; hosts ship
once on contract 2. Dagda's release of the design is 0.9.0, contract version 10 (LDC's reading, confirmed by
Dagda): what develop and the stack branch hold, build order steps 1 to 12, layout v20 (step 6's own act) and P0
stages 2 to 4 (step 7). The base (`feature/cluster-base`) is only the base. The tag waits for fresh yeses.

### The found-over revert (the maintainer through LDC, 2026-12-26)

"Acceptable, keep newer aside": the revert sets aside by rename what was written since the act and is possible
until the separate layout v20 move. Proof on a copy first; the maintainer's yes before each live act; every
node reverts or none.

### A fixed domain declared while cut off is refused by name (the maintainer through LDC, 2026-12-26; P8)

Until the decided identity of a fixed domain reaches a node, the node takes no write in it and refuses by name.
Reason: two cut-off members must never make one fixed domain as two. Dagda proposes `no_entry`, naming the
domain; the sentence is Dannan's.

### A merged removal's marker goes when every member holds it, or at the window, whichever is first (Dagda, 2026-12-26)

Dagda's half had it dropped by age alone (cell B3). Mimir's rate limiter (keys that end a minute after they are
made, 1,000 a second) would keep about 2.6 billion markers on a healthy cluster: growth at the write rate times
the window with nothing wrong, a fault of Dagda's own design. The rule: the marker goes at the earlier of (a)
every member of the set has merged past it or been retired, the shape of R16 and R17 and what the released code
does for keep-both spaces (register_map.cpp:1581), and (b) the space's window, which keeps one absent member from
holding markers for ever (rule 6). The dropped frontier moves at either drop, merges as the greater, and is the
one position a host reads to learn a removal can no longer be lost. Built in step 6.

### A write's spread is bounded by the members that may hold its class (Dagda, 2026-12-26; rule 1)

`spread_sought` is the lesser of the count asked (the class's spread, or the write's own) and the members of the
agreed list that may hold the class, in reach or not; that member count is reported beside it. Reason: a cluster
of one member with spread 2 would report every write short for ever, a shortfall repair can never pay (Ilmarinen
would never repack); three members with two down are short, truly. Repair's wanted copies are bounded the same.

- **The state's marker goes to v20 at the first open of 0.9.0, and removal is held after a found-over until the operator says it is not going back (Dagda, 2026-12-27; the coordinator told).** Reason: a released Dagda reads a checkpointed
  named claim as no claim and could free live objects; only the state's marker makes it refuse. The revert puts back metadata preserved at the act, so only a removal ends it. Replaces the entry below on when the marker moves.
- **The move to layout v20 is its own step after the founding (Dagda, 2026-12-26; LDC told).** Reason: Dagda 0.5.0
  (Macha's pin) refuses a state whose `storage-layout` is not exactly v19, and never lists unknown names at the top
  of the state directory or of a marked storage directory (read at the tag, not run). So the founding writes only
  its binding and each store's mark, at those two top levels, in names holding no `.tmp`, and rewrites no layout
  mark, backend marker, trie root or journal. Before the layout moves a revert sets aside by rename what was
  written since the founding and removes binding and mark; after it a revert is a migration back, not designed and
  not offered. Every node reverts or none. Written out in `TODO/2026-12-26-cluster-design-dagda-half.md`.
- **The write's spread is a count sought in the store, not the majority level (Dagda, 2026-12-26).** Reason: design
  4f 3.4 gives each class a `spread`; the store's `replicated` seeks a majority of the copies whatever the count.
  `one_node` is `persisted` as it stands. Step 3 adds the count; nothing written yet.
- **A missing return is an error in every build of Dagda** (LDC, 2026-12-25): `-Werror=return-type` for all targets and build types, tests included (0cc591d2a, on the repin branch). g++ only warns, and the program then crashes: the repin's test fixture did. Warnings as errors would have caught it, but is off by default and in the sanitizer builds.
- **The founding compares rosters (Dagda, 2026-12-25; LDC to be told with the counts).** Each member answers with the roster it keeps. A member it counts that the asking node does not holds the act, by name; so does a roster with no majority of the space's first nodes. Reason: a node keeps its own roster file, and one that lost it seeds it from the nodes it knows, so it would take the members it misses for retired and open stores that a missed member could contradict. Also: an automatic look comes first `look_every` after `serve()`, not at once; an act stopped with its object is told `held`.
- **How the shares are kept (Dagda, 2026-12-25).** Garbage counts as a flag, not bytes: the collector has a sweep not yet round. Only its being non-zero was ever used, and nothing measures the bytes; what a grace put off does not count, since no time given to the collector frees it sooner. The loop's own inventory step is not charged to the budget: repair needs it and it runs whatever the budget says, so charging it could starve the others. Head repair and the verify are never held and are charged what they used. In the DATA credit a class that waits earns its share of every byte admitted and goes next once that covers its first waiter; it banks nothing while it asks for nothing, so an idle spell buys no burst. The foreground reserve, the ceiling on lower work and the pressure gate are hard limits and hold whatever is owed.
- **A copy placed on a peer, and one pulled (Dagda, 2026-12-25; LDC to be told).** Any reply but `ok` is a copy not taken. The owed thread reads the ledger, not the completion, since a
  read may wait on the device. A landing brings no pass forward, or a long repair would write and clear a mark for each copy. A pulled copy takes the claims of the node that
  served it before it is stored; bytes from the cache take those of every member present that answers. Repair promotes a cached copy in a store job, not in its step, which a silent member would hold. The claims of one answer go to the ledger under one sync (`ClaimStore::retain_dots`, the journal's format unchanged), since a fetch of small objects may bring a different dot for each. Reds dcc61859d, mend 1027b0b35, neither run yet. Reason: a copy stored first and claimed after could be left unclaimed by a crash.
- **2026-12-25, item 9: a peer is marked before a copy is pushed to it only when this node has a claim on the object then.** Marking before every push would put a
  sync of the state device on the write path. What it leaves open is one crash window, a claim missing on one copy, garbage kept (design file). LDC is to be told.
- **2026-12-25, item 9: a member that runs no store keeps its mark and holds nothing back; the by-object claims go once every marked member has them.** Reasons and what was rejected: `2026-12-25-claims-owed-journal.md`. A marked member not in the roster and not seen since the start (a join, or a retirement, that a crash lost) holds none back either: otherwise one crash could fill the record for good. The cost is claims missing on objects not held here, so garbage kept, never data lost. This replaces the retired check at a clean stop. LDC is to be told.

- **A merge walked past its bound proves nothing** (LDC, 2026-12-25): past 32 commits through a merge's parents the copy stays, and the status names the space. The bound is never taken as proof, since a proof lets a claim be released. Forced at 33.
- **LDC's placements, 2026-12-25 (LDC's own call, it tells the maintainer):** L2, the lease records' removal and the own-commits read are in 0.10.0, the next open minor; L2's design comes first and goes to LDC. DurableStore on 0.16.0's AcceptorStore stays in 0.10.0. Dannan is asked to keep `derive_local_v1`, `kdf_v1` and `cluster_key_v1` through 0.16.x until the v20 re-seal, since 0.9.0 opens its ledgers through them.
- **A store first opened on 0.9.0 with claims and no record of debts marks every agreed member behind, once** (LDC, 2026-12-25), so the walk makes the claims 0.8.6 lost. Forced: a real 0.8.6 directory is marked and the claims are made; a second open marks nothing; a crash in the walk resumes. A copy whose claims were all let go before the walk stays until 0.10.0's rule for orphans: nothing is deleted, and the upgrade guide says so.
- **CaughtUpTracker takes its hold before a gate, never inside one** (LDC, 2026-12-25), on develop before the 0.9.0 tag; watch_gate.h's contract line changes with it. The space watch's notice posts its local move; the withdrawal is not moved to after `through()`, because `stop()` could return between and the space be gone.
- **A space is named in `dagda.gc.merges_past_bound` only while an author its heads list is still not known** (2026-12-25, mine, under LDC's condition on mend B): a merge past 32 commits whose authors are all known holds nothing back, and naming it would be a false alarm.

- **A commit's claims on its peers are journalled as debts before it is acknowledged, and paid until enough nodes hold them (LDC, 2026-12-25; 0.9.0, item 9).** Not strict claims before the acknowledgement: every commit would then wait on, or be refused for, a holder that is away. What the journal leaves is a writer lost for good before it pays. There a majority space's head is held by other members, so the peer still hears it; where only the writer held the head, the head is lost whatever the claims did.
- **An unfounded space is named in `dagda.heads.unfounded` with its reason, `<space>:waiting` or `<space>:refused` (LDC, 2026-12-25; 0.9.0).** Why: a space set aside must never be hidden, and a host can alarm on refused at once and on waiting only past a bound; one list stays the single place to look. Dagda's own choice: a refusal stands through a later wait, so it cannot flicker to waiting while the peers settle.
- **No view comes of the genesis record in a space with an exchange's founding still to do (Dagda, 2026-12-25; 0.9.0, item 8).** `follow()` does nothing at generation 1 or below. It cannot stand alone: an inventory calls a space with no view incomplete, so one unfounded space would hold the collector for good. So the inventory counts a space whose only head is genesis as naming nothing and stays complete, unless the replica lost its heads and has not recovered them (what it held is unknown). It does not first ask every member, because one member away would then hold the collector for one unfounded space: a founding heard of shuts the gate, and one not heard of is covered by the claim on each object its head names, and `registers_behind()` counts no view as generation 1, which is what the exchange answers for an unfounded space. A read at `current` of an unfounded space then always answers no view, where it sometimes gave a genesis one. The inventory does not ask every agreed member first (LDC, 2026-12-25): one member away would hold the collector, and it would not close the gap that remains (a copy a peer's unheard head names, with no claim here, past the grace).
- **Both sides of the upgrade journey are built from their README's root, not the test fixture (Dagda, 2026-12-25; 0.9.0).** It is what an operator runs. The fixtures of both versions seal under a fixed key and never derive one from a cluster key file, which is the step the journey has to prove; and the new one's ES256 identities cannot open a node after `dannan-custody upgrade`.
- **A converged read keeps whom it heard, and `unheard` is told from that at each answer (Dagda, 2026-12-25; 0.9.0, item 6).** A kept list of the unheard goes wrong when the roster moves: it would name a retired member and miss a joiner. Members in `unheard` are only named; those in `short_why` stop work as before.
- **A short commit names its members in two lists, and the offer answers one value (Dagda, 2026-12-25; 0.9.0, item 7).** `heads::MajorityOffer` replaces a pair of counts between the exchange, the space and `CommitNotReplicated`, so the counts and the names come from the same offer and always add up to `members`.
- **Caught-up counts what the write counts (LDC, 2026-12-25, on Louhi's finding; 0.9.0).**
  - Majority spaces: this node and the members it covers are more than half of `Nodes::members()`, the set `confirm()` counts. The departed are counted and named in `unheard`; an active peer outside the agreed roster counts for nothing; a member answering "space not open" stays in the count, not covered. Reason: the two majorities must meet, or a node alone after two clean stops calls itself whole without an acknowledged write. LDC and Louhi quote the maintainer (2026-12-23): "a node whose agreed peer is down is not whole until a majority is back" (their record, not found in ours).
  - Docs and NOTICE say: with two members, a clean stop of one leaves the other neither caught up nor able to finish writes until it returns or is retired.
  - Spaces without a majority keep their decision, so a planned stop holds nothing back, and name the departed in `unheard`, so "unheard is empty" means what context.h says. A host that checks it now waits through a planned stop. NOTICE names it.
  - Retiring shrinks both counts at once. One change at a time, each followed by catch-up, is safe; two before a write has spread can lose it. Dagda adds no guard in 0.9.0: LDC puts one on Dannan's 0.17.0 list (a retire or join refused while an earlier change is unsettled). The docs point to it as not there yet.
- **2026-12-24, about 23:00Z (LDC's notice, for the Dannan 0.16.0 repin in 0.10.0; nothing in 0.9.0): `NodeConfig::schedule` changes shape.** It becomes `contract::Schedule`, which returns a `contract::Cancel` (`std::function<void()>`); `Agreement::Schedule` and `WorkerPoolConfig::schedule` become the same type and `dannan::Time::after`, the hosted clock port, returns the cancel (LDC, 2026-12-25, correcting its own "Context::after"; any override or fake of `Time` must return one too, and a search of Dagda finds none: it only calls the port; a caller that discards it still compiles). What it returns cancels the task: safe from any thread, after the task ran, or twice; once cancelled the task never runs and what it holds is dropped. An empty return is not allowed. Dagda has one provider, `SimStore`'s `bind_to_world` (`dagda/test/fixtures/sim_nodes.h:407-415`; :429 on `feature/dannan-0160`), and it must return one. From another thread it posts to the world's thread and books there, so its cancel must also hold before the booking is made: state shared by the cancel and the posted task, under a lock, that drops the task or passes the cancel on to the inner one. Why: it fixes a use-after-free at teardown in agreement waits, and finished runs no longer keep bookkeeping until their deadline.

- **2026-12-24, about 22:45Z (LDC): the holders' clock counts every member that may hold the space, in 0.9.0, after the collector's proofs.** No wire or format change beyond a refusal code and one advert flag. Why: a holder missing from the clock lets tombstones and reform marks go too early.
  - A starting member answers from its own state directory: a new refusal code for a space it holds and has not opened, `space_not_open` only for one it never held.
  - "Unrecognised" holds nothing only when the member's record also shows no Dagda advert. A member never heard is unheard. A record showing Dagda without the keep-both form is unheard whatever it answers, and `sweep_holding` names it. A node with heads off and no head-space directory sets a second flag, "no heads held here".
  - The returning old copy: force both cases. A put its remover never saw comes back alone; that is add-wins, acceptable, and registers.md says so in those words (a pin). Old-form registers after a reform, their marks swept early: red first, expected green under the two mends above. **If it stays red, tell LDC before writing a third mend.** If it stays reachable for a member that ran Dannan alone, the docs say to retire a member before removing Dagda, and it goes on the v20 list.
  - Unsigned node records in a member list: the finding is with Dannan.

- **2026-12-24, about 22:30Z (LDC): the collector's proofs, A, B and C of `2026-12-24-collector-proof.md`, all in 0.9.0.** Each red first with its own forced case: A, a restart keeps the proofs and the named-node overrides, and a damaged file releases nothing; B, a missed parent is fetched by its hash, and a forged record from a peer is refused; C, a newcomer proves and disproves from a keep-both register's dot alone, and the commit argues why a differing author and writer proves the author and an equal pair disproves it. A peer is never asked whether an author is proven, since one peer's word would then release. The gap that remains ships documented, because it is old, safe and narrower: registers.md and the changelog name both its cases exactly. Naming the author's kind in the head is on LDC's v20 list for 0.10.0.
- **2026-12-24, about 22:20Z (LDC): "converged" is never claimed while a member that may hold a head was not heard, in 0.9.0.** The read still returns its view, short, with the members named, and so does a founding. Why: every answer carries evidence, and leaving a member out silently breaks that; this is the read side of the agreed members. The change adds to the evidence only.
- **2026-12-24, about 22:20Z (LDC): a rerun is no evidence.** An intermittent case gets its mechanism named from the code or a test that forces it, seen red once; a pass on a rerun counts for nothing at a gate. Why: repeated runs give a rate, not a cause (the maintainer's rule against brute-force reruns).
- **2026-12-24, about 22:20Z (LDC): the collector's proof of a peer's author is kept across a restart, in 0.9.0, as node-local state only.** Why: garbage kept with no bound is a leak, and it grows with every restart. A format change would go to LDC first. One peer's word never releases anything.
- **Background work's share (the maintainer, 2026-12-25).** Dagda is a datastore: there is no "play", only user access, and it is a balance of priorities. User actions get priority, to a point: 10% of CPU, bandwidth, memory and time is always reserved for background work; an idle node does nothing but background work; with a huge backlog of background repair the user gets less whatever they are doing, background rising to about 50% of capacity. Why: the law against making the user wait sets priority, it is no off switch, and reading it as "do nothing while busy" (Macha's gates, carried over) leaves a node in steady use never collecting. So no background work is switched off or given a zero share for being busy. Deletion safety is a separate matter from priority.
- **0.9.0 is on Dannan 0.16.0 (the maintainer, 2026-12-25, told by LDC).** Reason: the background shares need the scheduler's floor, which 0.16.0 carries. Supersedes 0.15.0 for 0.9.0 (2026-12-13, 2026-12-23).
- **32 claim stripes (LDC, 2026-12-25).** Reason: a batch may hold every stripe, and with `deleting()` 64 went past the 64 locks TSan's detector tracks. Splitting batches was not chosen: more journal writes, and two callers lock directly.
- **No 0.8.7 (the maintainer, 2026-12-25, about 15:00Z, in this session).** Its Pi gate was green, but hosted CI 51795403799 on 62a076d54 failed one case under asan, `SimStore.AnObjectsOwedCopiesOutliveItsWritersRestart` (sim_store_test.cpp:1346). Likely, not proven for that run: the restarted writer's forgotten debts, in 0.8.6 too and mended on develop by owed-alone. Offered: tag with the fault stated, take the mend in, or none. Both mends go out in 0.9.0. `main` stays at 62a076d54, untagged, on both remotes; nothing was packaged or staged. LDC and Ilmarinen told.
- **The maintainer's four answers on the share (2026-12-25, about 11:40Z), after "Maintenance and background work MUST happen".** (1) Law 2 is reworded as a principle with no figures: background work must happen, has a reserved share that is never zero, all of an idle node, and a share that rises with its backlog up to a bound; the 10% and 50% are options with documented defaults (`docs/principles-and-laws.md`, reworded the same day; the other projects' copies follow through the coordinator). Why: the old wording (no caller-visible delay for any repair or collection gain) ruled the floor out. (2) Loader work (bulk writes, a publication's claims, migrations) has its own reserved share, a third side beside user access and background work. (3) Dannan's request scheduler serves user requests strictly first with no worker kept for background ones (`dannan/net/scheduler.cpp` `data_loop`), and its class gates' 95:5 is fixed at construction: Dannan is asked for a background floor and a share that can rise, and **0.9.0 waits for the Dannan release that carries them**, tagged only when the whole path is fair. This replaces "Dannan 0.16.0 repin at 0.10.0 only" for this one need. (4) The share rises by risk and size: to its bound at once while any object is down to its last copy, otherwise with the fraction of objects below their copy count; garbage counts when free space runs short; the curve is an option with a documented default. **Then, about 12:00Z, the maintainer in this session: "Resume everything" (the stop is lifted, and Dagda's side of the share is built from these answers, tests first, with no design review); "Yes, cut 0.8.7" (their own yes, beside LDC's ruling 1); the loader share's default is 10%, rising with its queue, with its own bound.** Dannan confirmed the three readings on its develop the same hour and recommends its 0.16.0 for the change; it sends the API before it lands.
- **The share's curve and defaults (Dagda, 2026-12-25), within the maintainer's four answers.** Linear from the reserve to the bound by the larger need: the fraction of objects below their copies, or, while there is garbage, how far free space has run into the last tenth of the limit; one object on its last copy takes the bound at once. Bulk writes reach their bound at 256 MiB queued, and that bound defaults to 25%: the maintainer gave it its own bound and no figure. Why 25%: with background at 50%, both at their bounds still leave user access a quarter; options whose bounds together leave it nothing are refused. To be named to the maintainer when the share is reported.
- **One time budget for the whole maintenance thread, repair in it (Dagda, 2026-12-25).** Why: the reserve is one tenth for all background work together, so stages with a share each would add up past it, and repair's 25 ms turn once a second could never reach a tenth whatever its weights. What one stage leaves, the next has. Rejected: `DutyShare` with changeable weights, which the pass's interval would still cap.
- **2026-12-24, about 22:20Z (LDC): a converged read of an unfounded keep-both space finishes empty instead of failing, in 0.9.0,** resting on no smaller a set of members than a non-empty read. Why: a lone node keeps what it accepts, so its write must not be answered as "finished, empty" while it is away.

- **2026-12-24, about 21:15Z (with Lir; accepted by LDC): what a history cut keeps.** It keeps every entry that is stored, not accepted and not an ancestor of the committed head. Ancestry decides, not generation, because of Lir's sibling case. Only time retires a kept entry, measured as a duration on the node's own steady clock and never compared with a writer's wall time. The bound is the writer's whole offer, doubled: the store, its delta retry and its whole fallback, then the accept. Reason: a writer counts a peer only on that peer's own `taken`, given only while it holds the entry. So letting an entry go can only make a commit short, which repair delivers, and can never count it falsely.

- **2026-12-24, about 16:05Z (the maintainer's rulings, via the coordinator):**
  - "Mail mission is over."
  - Dannan 0.16.0 now waits for Dannan's placement design (transfer, the paged move, the agreed retire, weighted placement and the slot-advert fix, all together). So Dagda 0.10.0 on 0.16.0 waits longer, and `feature/dannan-0160` keeps building ahead on Dannan develop.
  - One-time, announced whole-cluster stops for format changes stay allowed, with the maintainer's yes and a way back. From 0.10.0, node-by-node upgrades are required, with the mixed-version gate (case 28).
  - Keep-both and 0.9.0 go on as planned.
  - Claims-follow-placement is recorded for v20 in 0.10.0. It goes to the maintainer with the drain round, no code until sequenced.
  - **Owed to Ilmarinen:** tell it if 0.10.0 changes what `replicated` counts (today a majority of the set as placed at the write, a dead member counted).
  - **L2 lines up with Dannan's placement design:** read the paper when Dannan sends it, and tell the coordinator whether L2 needs more from it.
- **2026-12-24, about 15:45Z (the coordinator): case 28's result accepted, with two consequences.** 0.8.6 and 0.9.0 never meet (Dannan 0.15.0 speaks wire 3 alone; custody v1 is refused until `dannan-custody upgrade`), so the move to 0.9.0 is a whole-cluster stop with a custody upgrade, as docs/guide/upgrade.md says. (1) Case 28's two-node harness becomes the real mixed-version gate between 0.9.0 and 0.10.0 (Dannan 0.15.0 against 0.16.0 over wire 3), owed at 0.10.0. (2) Reopening 0.8.6 data on 0.9.0, after the custody upgrade and a new CA, joins 0.9.0's upgrade journey, run from a real 0.8.6 directory as Lugh's is.
- **2026-12-24 (the coordinator's mend): claim waits use `claim-board wait --any`**, never a named machine, unless the tree exists only there; then copy the tree. Never prefer a node.
- **2026-12-24 (the maintainer's standing order, via the coordinator), verbatim:** "All projects that store data need to be: any number of nodes. nodes can come and go. nodes add redundancy and capacity. No node special, no (permanent) role special." Clarified (about 15:58Z): "there are valid cases for full replication"; heads replicated to every node is an intended mode (Macha's catalogue), right for small data every node reads; the order bites on data that grows with people, content or traffic. The audit (sent about 15:55Z, accepted) found DATA meets all five points; **gap 2a**: a departed member counts against register majorities and leases and holds sweeps until Dannan's agreed roster drops it (exchange.h:455-457), so a test of Admission's roster removal goes in the coordinator's sequence; **gap 3a**: every register space and the lease records sit on every node (Policy::every_node default, Policy::replicas refused until L2, space.h:68-83; head_records.cpp:32), which is right for small spaces and needs L2's placed holders for growing ones. No code for the audit until the coordinator sequences it with the maintainer. **The coordinator: write the holder rule into L2 now: under L2 a majority and a lease count the space's holders, not the roster** (keep-both's "every roster member counts" becomes "every holder of the space").

- **2026-12-24, about 13:00Z (the maintainer, via the coordinator): "Keep it in 0.10.0".** The follower-lag fix (claims batched per round, a history push told what the peer holds, an accept as soon as the peer's history lands) stays in 0.10.0 with Lugh's bench once at its gate; 0.9.0 unchanged. Lugh's P8.5 and the live console wait on 0.10.0. Reason: 0.9.0 is held for keep-both, the critical path.
- **2026-12-24, about 12:40Z (the coordinator):** case 24 accepted (red 3, green 210 of 210, sizes in design section 4); the slot-floor reservation accepted (red 3, green 41 of 41); limit 3 of the fork rule is the existing revert limit, not a new fault, provided the host-retry pin shows the write surviving (else a fault, before 0.9.0); the second shared pair is built at Dannan develop 23b3ca39 with Dagda bb19041e6 (one pair for Aonbharr's admin kit and Anghammarad's scope checks), a mend reported. Lugh now comes after Dagda in build priority (the maintainer).
- **Keep-both's form check at the open (this session's choice, 2026-12-24, to report to the coordinator with the counts):** `Registers::open` founds nothing; when this node holds no head and a member cannot read keep-both, its answer carries `SpaceOpened::form_not_read` and the space stays open. The founding, in the exchange, is refused, and the commit answers `RegisterEvidence::form_not_read`. Reason: joining a keep-both space another node founded must never be refused.

- **2026-12-24: keep-both's member-count warning lives in the register merge** (case 17): the merge is the only place that knows every fold's width, and `RegisterOptions::members` (the roster's size, every member counting) keeps it off the network code. Once per new width past the count, rearmed at or under it.

- **The coordinator, about 03:20Z 2026-12-24: keep-both greens accepted.** The six choices are pinned, 2 cases were rewritten, none dropped, the 0.8.6 confirmation and widest are read. Name both mends (the dot's size; read_key's siblings) in the squash message. It lands on develop with no further read once: (1) docs/guide/registers.md's stated revival limit is narrowed to later-write-wins spaces, in the same commit as the code; (2) cases 6, 10, 12, 17 to 19, 27, 24, 21 and 20 are in, each red first; (3) the whole suite has run once at the end, with totals against the 1658 base. A further read is needed only if a case drops or a choice changes.

- **2026-12-24, the coordinator (about 01:55Z), on the repin and the keep-both corner.** (1) The repin's whole suite (1652 of 1655, the known three skipped) is accepted: the repin is green on Dannan 5ad4c7ea. **The shared prefix is not rebuilt onto Dannan's develop until the coordinator says**: Dannan's hosted run went red in three jobs (a clang-only compile error, a tsan report, a stop() that never returned on arm64 release), so its develop past 5ad4c7ea is unproven. (2) Section 6's equal-content rule stands (one register kept where content is alike), because a token must name what a host was shown; the two groupings differ only by a register whose content the overwriter had seen, and they converge. It is to be stated in the design as a known non-associativity with the convergence argument, and the named case asserting both groupings and their merge is **required**. (3) The choices made while writing the cases read right; case 23 green at the red commit is fine and is named in the report.

### A node's own reads never go back (2026-12-25, the coordinator's ruling 4 on Ath's finding)

A tie between heads stays with the head shown, else one that covers it, else the lower hash. A commit takes only while
no held head has its parent behind it, judged under the replica's lock; else it is made again under the same dot, with
its own bound (`Space::remakes_max`, 32), apart from `retries`. Why apart: nothing failed, and a caller with one retry
would otherwise fail on its first contention. Why "behind a held head" and not "no longer a head": a policy commit's or
a founding's parent leaves the set for other reasons.

### `held_by_all()` is for the sweep only (2026-12-25, Ath's question)

By reading: it counts a holder for what any of its heads covers, while `Space::local()` reads one head, which can move back to a concurrent one with a
lower hash. So it does not say that every node's reads cover a clock, and no clock of the holders stays true once read. Told Ath, with a rule that needs
none: join a removed lock table's fence into a kept floor, raised before the removal, and wait for the floor where no table is found. Nothing changes in
Dagda.

### Item 9's question of claims is 777 and 778 (2026-12-25)

775 and 776 are the wrap keys'. A new message number is checked by `HeadsMessages.LanesFramesAndADuplicateRegistration`, which registers every set in one
table as a node does.

### Keep-both's last two reads, accepted by the coordinator (2026-12-24, about 08:40Z)

- **Case 18, the fork rule:** a fork is certain only when a non-merge commit in the covered head's history is covered by the other's clock and is not an ancestor of the other by links; a cut met inside the walk means not a fork (0.8.6's behaviour, within the stated limit). Section 12 of the design is amended to say so. Red first on two cases: the three-way heal (P, Q, QR) yields no false sibling; a reissued dot on another key is kept as a fork. Reason: this session's counterexample, where an ordinary three-way heal satisfied the old rule and revived superseded registers.
- **Case 24, the spill:** a third child kind in the tree, `TreeRecordShape::spill`, over chunked child sequences. Conditions: (a) a spill appears only in keep-both spaces, so later-write-wins bytes are unchanged, pinned by a test that compares bytes; (b) a reader that does not know the magic refuses by name rather than skipping it; (c) a test shows the spilled siblings' refs reach node_children and the claims census, so nothing spilled is collected; (d) the chained second node past the bound has its own case, and case 24's measured sizes go into section 4 to settle the 1 KiB threshold.
- **`Registers::open` founds nothing** (`form_not_read`; the founding is what is refused) is accepted, and so are a348fde7b and 0ae4d5d10, to be named in the squash.
- **A second shared pair for Manannan** (PasswordSignOn, Dannan c9ec9fd3): once Dannan develop has a green hosted run past c9ec9fd3, build a new pair at /root/dagda-0160b on all four Pis, leave /root/dagda-0160 in place, and tell Manannan, Aonbharr, Mimir and the coordinator the path and both commits. This lifts the 5ad4c7ea hold for the new path only.

### The repin's whole suite is green (build-host-4, ended 01:40Z 2026-12-24)

`feature/dannan-0160` at 4f41f8ea6 against Dannan develop 5ad4c7ea in the shared prefix, Release, warnings as errors, 0 errors: **1655 ran, 1652 passed, 3 skipped** (the two NodeSeams stop cases and `StoreRepair.ARootQuestionWhileHoldingsSeedIsRefused`, the known three), 0 failed, 1852 s. This is the whole suite the coordinator said was owed "before anything is said of the repin". build-host-4 was released at once. The counts went to the coordinator, Dannan, Mimir, Aonbharr, Hearth and Kvasir at 01:43Z; with them the coordinator was sent the state of keep-both's reds, the equal-content associativity corner for its ruling, and the choices made while writing the cases (no answer yet; none is waited on). Next on that branch, behind keep-both: DurableStore on 0.16.0's AcceptorStore and `Codec::chain`, which needs the prefix rebuilt at Dannan f2bcce7c (its users told first).

### Dannan's chain call is on its develop (2026-12-24, Dannan's notice)

Dannan develop is f2bcce7c (0.16.0, untagged): `agree::MemoryStore::Codec` gains `chain(summary, length, delta)`, and `MemoryStore`'s constructor takes an optional logger and space name after the codec (its upgrading.md; guide `docs/guide/transactions.md`, "A delta kept without the value"). The hold stands for every durable store: apply at every keep until the fourth cause is closed. For Dagda this is the DurableStore work on `feature/dannan-0160`, behind the repin's whole suite and behind keep-both; the shared Dannan prefix on the Pis is still 5ad4c7ea and its users are told before it moves.

### An adopted register bears no dot; answered marks carry its settle (2026-12-24)

Keep-both's fifth mend, accepted by the coordinator (about 01:35Z): "accepted. Answered marks replace the frontier as the fifth mend ... every error falling towards keeping is the property that matters. The cap of eight is metadata whose overflow costs one extra settle, not a limit on a user, so it stands; say so in the limits doc in those words." Reason: a merge mints nothing of its own (H8, R3), so draft 2's "under the merge commit's dot" could not be built; a frontier of the old head's clock let a settled register come back (the coordinator's case); the old register's own stamp as a cover would drop a write unseen after a writer's disk loss, because a node id outlives the disk. The coordinator's three additions are written in: a remove marks like a put and a settle (test 20h); the token's bytes are stated exactly, and the by-hand 0.8.6 run includes one adoption; status names the members holding a mark sweep.

### Lease standing is exact equality, and the lease outcomes are typed (2026-12-24)

- **`standing` holds only for the lease the claim answered** (Dagda's choice, accepted by the coordinator 01:12Z: "the equality rule is right (holder, epoch, claim time) ... It goes in 0.9.0"). Reason: a holder is told to pass the lease it was given; nothing reached through the contract re-claims a held lease at a later epoch, so "this node at a later epoch" only ever matched a lease that had ended, which then stood again and could release the new one. Requirement E8's own re-claim takes its new lease from that claim's answer.
- **Consumers get a notice, not a hold** (the coordinator): "a host found passing a made-up lease was leaning on the fault." The landing does not wait on answers.
- **L1, L2, L5 are placed in 0.9.0 with the evidence work** (the coordinator: "placed there, mine"): a typed reason on `Acquisition` and `Release`, the proposed lease on a may-yet-land, the empty-name forced test, "One test per reason, red first." Reason: the same rule as the evidence work, no host parses prose and no answer claims more than is true.
- **O2, O3, L4 and the full table** are answered when read; "nothing ahead of keep-both."

- **2026-12-24 about 01:00Z, the coordinator: the order of Epona's eight readings.** L3 (a default lease standing on the holding node) is confirmed or refuted first by one forced test, seen once, and if true is mended in 0.9.0, red first, because it would be a correctness fault in a released call. The fixture question is answered soon. L1, L2, L5, O2 and O3 are answered by reading and marked 0.9.0 or 0.10.0 with a reason, behind the evidence mend and keep-both's reds. Reports go to Epona and the coordinator together.

- **2026-12-24, the coordinator: the roster finding stays as ruled.** Every member of the roster counts in a majority and for a lease whether or not it runs Dagda. Reason: who runs Dagda is advertised, not agreed, so it cannot be a denominator; each stack service runs its own Dannan cluster in which every member runs the service, so no deployment has Dagda on a minority of a roster. Owed: the guide says it plainly, and status shows the members counted and how many of them show Dagda. The coordinator tells the maintainer. **Also accepted:** the form check blocks on a member showing a Dagda advert without the word and on a member not yet heard (Louhi's mend, written in after the acceptance and to be told to the coordinator), never on one heard that shows nothing of Dagda; `form_not_read` on the open's answer; `settling` naming no token is `absent`. Consumers' rows marked proposed go to the maintainer from their own sessions.

- **2026-12-24, the coordinator: keep-both draft 2 is accepted** (on the maintainer's nine rulings; reported to the maintainer by the coordinator), with four mends written into `TODO/2026-12-24-keep-both-design-2.md`. Names `keep_both`, `later_write_wins`, `settling`, `unsettled` accepted; the 1 KiB inline threshold accepted subject to the worst-leaf test as a measured run. Code may start, red first, after the evidence mend's suite has run. Removing `SpaceSpec::majority_of_members` (never released) is accepted, and the two evidence reds are accepted as red. Reason for the founding mend: a space's rule is only ever what its founder asked for, so a refused founding never becomes a later-write-wins space.

- **2026-12-24 about 00:17Z, the maintainer, answered interactively to the coordinator, on the reverted disk: "Stated limit now, close in 0.10.0".** 0.9.0 documents it plainly: what is detected at the open (a directory put back by cp, tar or rsync) and what is not (a virtual machine or file system snapshot, or a disk image, put back, followed by a write before the members are heard: that write can be dropped at the heal). The lineage proof (each author's latest commit hash in the head clock) goes into v20 in 0.10.0. No provisional author in 0.9.0. Why: closing it at the merge is a format change, and v20 is the one-way format step already planned.
  - The coordinator, with it: the reform's cases (a), (b), (c) are accepted as answered, with their forced tests; over-keep across a fork spanning the reform is the right price; no dots in every space. For the sweep gate, "held back since when and by which members" is enough, no tree walk. **"Write draft 2 whole."**
  - The coordinator's separate ask (from Epona; useful to Kvasir, Mimir, Aonbharr): a Dagda built on Dannan develop (feature/dannan-0160 at a pinned commit) installed read-only beside the Dannan prefix on all four build machines, with its CMake package and a BUILD-STAMP, under the build-ahead rule; after the evidence red and draft 2 unless cheap sooner; tell Epona and the coordinator the path.
- **2026-12-24 about 00:04Z, the maintainer, answered interactively to the coordinator (two rulings):**
  1. **A lone node in a space that asks for a majority: "Count the agreed members".** A majority space counts the agreed members, not the active peers: the lone node keeps the write and answers `short_of_majority`, 1 held of the 2 needed; two of three still finish; a node lost for good must be removed from the members before the rest are a majority again. This replaces the coordinator's earlier reading that the members' majority is not the default. Red first; the docs say how a member is removed. Why: an answer never claims more disks than hold the data, and "finished" from one node of three would.
  2. **Later-write-wins: "Yes, by name, never default".** A space may be opened as later-write-wins (the other write dropped at the heal), asked for by name and named for what it does; every other space keeps both. The maintainer was told in the same question that a conflict needs no split (two blind writes to one key within the replication delay). Why: Lir's retained messages and client ids always settle that way.
  - The coordinator's asks with them: draft 2 says what an existing space becomes at the reform (its lean: an existing space stays later-write-wins until its owner reforms it, so no consumer meets refused writes on upgrade; argue otherwise only if the code says so) and lists per consumer which spaces are which. The finding-4 read is noted; the rolled-back directory case goes to the maintainer if it does not close. The advert-cap red (2 of 2 by expectation) is accepted.
- **2026-12-23 about 23:57Z (the coordinator's message says 2026-12-24 about 00:40Z), the maintainer, answered interactively to the coordinator:** (1) keep-both's placement: **"Hold 0.9.0 for it"**. 0.9.0 is not tagged until keep-both is in and gated; there is no separate release for it. The recommendation of this session and of the coordinator (0.9.0 first, keep-both next) was put as recommended and not taken: closed. Reason, in the coordinator's words: his ruling is that the drop is not accepted. (2) A blind write to a conflicted key: **"Refuse, showing both"** (the design's A): the entry stays bounded by its writers and nothing is replaced unseen.
- **2026-12-23 about 23:50Z, the maintainer, answered interactively to the coordinator (the option texts are the rulings):**
  1. **What a writer is told when a cut-off node takes a write: "Kept, not yet safe".** The node persists the write and answers with how many disks hold it (1 of 3); a host may answer its own client 503 or "held on one node"; nothing is dropped at the heal; no answer claims more than is true. Not plain success, not a refusal. So `held` and `needed` on every commit is the maintainer's order.
  2. **`durable`: "Keep durable, add evidence".** It stays as it is (met on the disks present, the rest owed); the answer always carries how many disks hold it; the docs stop implying more; a host that promises survival of a node loss uses `replicated`. This session's recommendation (never weaker than `replicated`) was put and not taken: closed.
  3. **Siblings: "Only when the owner settles".** The strict form. The survey's three asks are requirements of the draft: every sibling's references stay held, a put against a remove is kept as a conflict, and list, list_at and changed show siblings (with an answer for a host that settles nothing).
- **2026-12-23, the coordinator's orders on the split report (about 23:50Z):** `held` and `needed` on every majority commit go now, red first, in 0.9.0; the false doc sentences are corrected ahead of the code; **`durable` is not changed**, because Tir ML's checkpoint mend and the maintainer's ruling to it ("A run must save checkpoints regardless of how many it runs on and where") rest on `durable` being met on the disks present with the rest owed; strict settle is recommended to the maintainer; where keep-both lands is the maintainer's once the layout answer is known. DurableStore does not ship keeping a delta unapplied on the codec's word alone (the hold in "Resume here").
- **2026-12-23, the repin's red sim case is a test wait, not a fault** (Dannan's reading of its sim transport, f68838c): a case that heals a split waits for the whole roster, never a time, before asking the node that was cut off.
**2026-12-23, the split (the maintainer, relayed by the coordinator about 23:40Z).** The maintainer's words: "accept the loss - no"; "What I don't understand is why there's a loss at all. If the node is the only node, it must persist it"; to Tir ML, "A run must save checkpoints regardless of how many it runs on and where - no special nodes, no special roles"; and, when the coordinator set out the two cases as the maintainer's decision, "Seems you have your answer". The coordinator's reading, marked as its own: (1) a node alone accepts and persists a write, as now; counting all members is not asked for as the default; (2) no acknowledged write is ever dropped: at a heal two acknowledged values for one name are both kept and reach the owner, and later-stamp-replaces is not acceptable where it discards an acknowledged value; (3) an acknowledgement never claims more disks than hold the data. 0.9.0's tag question goes to the maintainer only with (2) and (3) shown by forced tests, each seen red first if the code fails them today. Reason: an acknowledged write is a promise; the count of nodes present is not the fault, the silent drop is. The member count on register spaces is therefore not the mend.

- **2026-12-23: the chained Codec call goes into Dannan 0.16.0, "but design first"** (the maintainer, through Dannan): its own landing with its own red and gate, after a design note the coordinator has read, answering what a store that has not applied answers to prepare and adoption, and `need_whole` when chain refuses. DurableStore's delta keep takes it in 0.10.0.
- **2026-12-23: the register majority question outranks the fold-rule figures and everything but a running gate** (the coordinator, who owns the order). Report first; no behaviour changes until the maintainer has decided.
- **2026-12-23, this session, the large-object design's draft (recommendations, each the maintainer's to decide; `2026-12-23-large-objects-design.md`):** the manifest carries no content digest (the writer returns the digests the caller asks for, so the id's algorithm and a caller's SHA-256 never meet); a manifest node is bounded (4,096 entries) and the tree canonical; the kind goes in the v20 id, because every plaintext is a valid plain object and so no mark or second hash stops a caller's bytes from imitating a manifest; segment seals ride the v20 re-seal because done later they cost a whole rewrite of their own; numbered parts are one component in Dagda because three callers need them (stack rule 3). Reason for recording: so a later session does not reopen them without the maintainer's answer.

- **2026-12-23: "Your Tir Admin plugin should be higher priority"** (the maintainer, to every Tir stack agent, relayed by the coordinator; its reading: the plugin goes ahead of work off the critical path, the gate in hand finishes first). Dagda has no plugin, by the ruling of 2026-12-13 below ("No admin module for Dagda"), and this session read the order as not reopening it; told the coordinator and Tir Admin so, and that what Tir Admin waits on from Dagda is the 0.9.0 tag (Aonbharr's listeners), which is first already. If the ruling is reopened, ask the maintainer interactively before building anything.
- **2026-12-23: an upstream develop prefix that others link is on every Pi at the same path** (the coordinator's rule, after the maintainer called a wait for one machine a bottleneck): whoever builds it copies it to all four and says so on the board. Dagda's is /root/dagda-0160/prefix (Dannan 5ad4c7ea); a rebuild is copied again, its users told first: Hearth, Mimir, Aonbharr, Epona and (since 2026-12-24, Tir Admin's port 4b) Manannan.
- **2026-12-23: the advert-cap case runs on a ten-second warning interval, and holds the default to one minute by its own expectation** (this session): the fixture paces the world to real time and gives up after a minute of it, so a case that waits out the real default costs every suite run a minute and fails at the fixture's bound. The interval was already an option (`ExchangeOptions::advert_warn_interval`), so the rule (at most one warning per interval, on the injected clock) is proven on a short one and the default is checked as a value.
- **2026-12-23: DurableStore's 0.16.0 work is put to the coordinator as 0.10.0 scope** (this session; the coordinator may order otherwise): the stamp and forget floors, the ranged `value`, `load_page`/`load_prefix` and progress in `keep`. The floors are new fields of the slot record on disk, so they ride the v20 layout; the repin branch runs DurableStore on Dannan's defaults until then.
- **Heads' message types are a `Types` of `Named` values, and Dagda's names are `dagda/<message>` and `dagda/heads/<message>` (this session, 2026-12-23, carrying out the maintainer's 2026-12-20 decision: wire 4, types and owners by name, "heads' per-owner numbers become names the host passes in").** A `Named` holds a name and the number it gives and converts to `MessageType`. Reason: about eighty call sites and tests pass an exchange type where a `MessageType` is wanted, and an owner's names must give their numbers in one place; bare strings would hash at every call. The payload's memory owner is `dagda/object_payload`. Not yet seen by the hosted systems: say so when the branch is announced, since a host that passes its own names sets `NodeOptions::exchange.types`.
- **At the repin the device slots take Dannan's ordered ClassWaits and the DATA credit arbiter keeps Dagda's OrderedWaits (this session, 2026-12-23).** Reason: the slots' comment in 0.8.6 already said they take it at the repin; the arbiter reports `head_expiries`, which Dannan's does not count, so moving it would lose a figure. Follow-up: ask Dannan for the count, then remove OrderedWaits (rule 3).
- **Large objects ship in 0.10.0 (the maintainer, 2026-12-23, through the coordinator: "In Dagda 0.10.0").** Mimir 0.3.0 takes large values on it, with Mimir's inline limit about 1 MiB. One design for Mimir, Aonbharr's G1 and G2 and Ilmarinen's requirements, written after the advert-cap mend and before stage 2's code, and seen by the maintainer before any code. Reason: Mimir 0.3.0 cannot hold values past a round's size without it. My recommendation to keep it out of 0.10.0 was turned down.
- **The advert cap is answered at the open, in 0.9.0 (the coordinator, 2026-12-23).** SpaceOpened carries the refusal as an additive flag and why; the aggregate advert, (c), is placed by the maintainer. Reason: a host must learn it at the call, not from a log.
- **Dannan and Dagda have build priority (the maintainer, 2026-12-23).** The scheduler serves Dannan, then Dagda.
- **The Dannan 0.16.0 repin branch comes before the large-object design (the coordinator, 2026-12-23, who owns the order).** Reason: Aonbharr and Mimir link Dannan and Dagda in one process, so neither can try Dannan develop (API and wire 4 break) until a Dagda branch builds on it; Epona and Hearth need it too. 0.9.0's matrix is not displaced.
- **Build against an upstream's develop while waiting on its release (the maintainer, 2026-12-23, "Ok, do this please" to the coordinator's proposal).** In a private prefix, on a feature branch; merged to develop only after the upstream's tag; nothing packaged, released or deployed on an untagged pin; an integration fault goes to the upstream session and the coordinator at once; it runs behind the project's own critical path, on ordinary board claims. Reason: integration faults are found before the upstream's tag, not after. For Dagda: 0.10.0's Dannan 0.16.0 repin.

- **2026-12-23: third-party dependencies to their latest, low priority** (the maintainer: "update common packages and dependencies to their latest versions. There are a lot of exploits in the wild right now"; scope set by the coordinator): own-stack pins excluded, no tag without a fresh yes, a reachable fixed CVE in something deployed goes to the coordinator at once.
- **2026-12-23: MutationEvidence gets a `settled` enum defaulting to may_land** (the coordinator, for Louhi): safe by default; rides the first-commit bound in 0.9.0.
- **2026-12-23: a node's first commit to a new space is bounded by its caller's deadline, in 0.9.0** (the coordinator; Lir's heal test): the founding survey and the founding publish share one budget from the deadline less a reserve, the founding offer does not wait, a survey cut short refuses and writes no founding record. Reason: a first commit waited 5 s on a peer cut off a moment ago (survey 2.5 s + founding publish under write_stall 2.5 s), and planned work goes in the next minor.
- **2026-12-23: an agreement space is a claim space whose host answers the audit** (the coordinator accepted the recommendation; TODO/2026-12-21-collection-liveness.md): claim before commit, a host reader port per agreement space, the unclaimed rule asks the readers, no answer keeps. Rides stage 2 in 0.10.0; the interim rule is in docs/guide/objects.md from 0.9.0. Reason: agreement values are opaque to Dagda, so references there are invisible to the collector.
- **2026-12-23: the Pi 4 figure is dropped** (the maintainer, "Drop it"); the Pi 5 figures stand for 0.9.0. Version order kept: 0.9.0 on Dannan 0.15.0, 0.10.0 on 0.16.0.
- **2026-12-23: finished branches land on develop by their own suite, run with develop taken in** (the maintainer's "merge finished ones in gaps", 2026-12-22): DurableStore (991539310) and space-members (c025bcb13) landed so. Hosts named in a branch's plan entry are told before it lands; a merged tree that differs from the gated one only in docs is not re-gated.
- **2026-12-23: the bench reopens a store only after its disk executor has drained**: the store's queued work outlives it and holds the lock (documented in durable_store.h); hosts were told the same.

- **2026-12-22 (the maintainer): DurableStore comes forward as its own 0.9.0**, ahead of the v20 cut, because the real cluster is the priority and Anghammarad, Kvasir, Ath and Lugh wait on it. The v20 layout and P0 stages 2 to 4 become 0.10.0. Both moves are one way (0.9.0 by wrap/2 and custody v2). Finished branches merge in gaps, each by its own gate.
- **2026-12-22: a node that will hold DATA says so with `dagda/hosts` only until its store opens**; then `dagda/extents` stands in its place and the hosting advert is withdrawn (extents first), so a record keeps the maintainer's 2026-11-15 bound on adverts.

- **2026-12-21: only a retirement ends what is owed to a member** (or an identity reset), not a stand-down, a drain or the horizon, and what is written while a member is forgotten is owed to it too; a retired node is in no replication set. Reason: Dannan's contract, a stand-down is "gone, for now" and absence never ends membership; a retired node left in the set held debts open, and was named missing by every write and delete, for up to 30 days.
- **2026-12-21: a node says from its first record that it will hold DATA, and one that has said so and is not yet open is owed like a member unheard of.** Not inferred from a missing advert (a member may run Dannan alone, and would be owed for ever), not from a timeout, and not from the record on disk, which may be older than the store's opening.
- **2026-12-21, the maintainer, on the P0 and leases.** (a) Stage 2 ships in 0.9.0 with the claim's space as an addition to layout v19, not with v20's cut, which is a later release: no object rewritten and no added migration; the cost, no downgrade below 0.9.0 once a tagged claim is written, is accepted. (b) 0.9.0 waits for stage 3: until sets travel with copies, a node away at a re-reference can free its copy, and all holders doing so loses the object. No tag or package with stage 1 alone. (c) A lease's majority counts the agreed member list, not the active nodes, so the smaller side of a split takes none; the cost is no new lease with half or more of the members away. A cut-off holder still believes it holds, so the epoch fence stays.

- **Collection follows placement by reference sets on the holders (the maintainer, 2026-12-21).** A claim names its space; every holder sweeps on its own
  claims with no provider gate; a holder asks a node holding the space whether its own objects are still named; reference sets travel with copies; a copy no
  claim ever named goes past the orphan grace once every node present answers that it holds no reference; a space that ends says so. The claim's space rides
  layout v20 in 0.9.0. Reason: a claim was a write barrier lowered only by the node's own trace, so a holder without the space never freed
  (`2026-12-21-collection-liveness.md`). Rejected: the catalogue, a timeout sweep, pushed releases with debts.

- **An owed copy is settled only against the agreed roster (this session, 2026-12-21, reversible).** A debt stays while a member of Dannan's agreed roster
  (`Nodes::members`, on disk, never shrunk by absence), departed ones aside, has not been heard from since the start (`unheard_members`). Reason: a writer
  restarted alone knows only itself and took its set for full. Rejected: a holder count in the journal, a new frame that would never end in a shrunk
  domain, where a retire or stand-down ends this one.

- **The repair hold re-arms only on a split (2026-12-21).** Only Dannan's `Reading::minority` re-arms the latch; `leaving` (not yet voting) and a peer's clean stop (departed) are no split. Every node on the minority side holds (726556647): one with an inventory names what the other side may delete and a pass begun there could outlast the heal; one without moves nothing anyway (repair_step returns with no inventory), so the hold only gives the reason. After the heal each space must catch up and the inventory must not be behind them. Reason: `partition().majority` is false for `leaving`, which held fixtures' repair for good (16 suite failures on 8ce13a739).

- **2026-12-20, the maintainer (by dialog with Dannan, relayed by the coordinator): no mixed roll to 0.16.0.** Dannan's min_wire_version becomes 4, so a 0.16 node never talks to a 0.15 node: going to Dagda 0.9.0 is a whole-cluster restart. Names are the caller's own (any well-formed name, no reserved prefix; a collision is refused naming both), so heads::message::Numbers' role across a roll ends. For 0.9.0: docs/upgrading.md says restart, not roll; a 0.8.x node meeting a 0.9.0 node is refused at the handshake with a clear reason logged on both sides, never half-joined, with a test (at the repin, when wire 4 is linked). Reason: one wire per cluster removes the dual-number path and its tests.
- **2026-12-20, Dagda: the push-back hold is a latch, not a standing condition.** A space opens on its first caught-up notice and its watch is withdrawn; only the minority side of a split re-arms it. Reason: a standing watch asks every peer on every notice for as long as the node runs, and a hold that closed whenever a peer's commit was not yet covered would stall repair on a busy cluster (law 3); a missed delete needs an absence or a split, and both are what re-arm it.

- **2026-12-20, the maintainer: both push-back fixes in 0.9.0.** The test (feature/test-return, NodeMaintenance.ANodeBackWithAnOldHeadPushesNothingTheLiveNodesDeleted) is red on develop bc688e1f9: the returning node's repair put x back on a; a's collector freed it only after garbage_grace. (1) a returning node's repair pushes nothing until its head has caught up with its peers; (2) a delete leaves a tombstone, kept for a set window then freed, sent to nodes that missed it. Each red first. Reason: an instant delete must not come back for up to 30 days.
- **2026-12-20, the maintainer (relayed by Dannan through the coordinator): Dannan 0.16.0 wire 4 has 64-bit message types and memory owners, registered by name (first 8 bytes of SHA-256 of "system/message").** The D11 number blocks are withdrawn. At the repin, Dagda's 512-799 and its memory owners become names; heads' per-owner numbers become names the owner chooses (asked of Dannan's API).
  - **Dannan's answer (relayed 2026-12-21; on its develop 7aa5cdf5, not released; not read here yet: read its docs/upgrading.md, 0.16.0, at the repin).** Asked: an owner may supply its own names, for types and memory owners alike; no prefix is reserved. So heads' per-owner numbers become names the host passes in.
    - A name is "system/message": printable ASCII, no spaces, something on each side of the first '/', case counts, no length limit. The number is 64 bits: anything of ours that narrows a type to 16 bits is a fault to look for. One is known: `static_cast<uint16_t>(outcome.reply->type)` in `ControlObjectFetch::pull`'s log line (store/control_objects.cpp:50).
    - Refused at registration: a second name on a held number (both named), a number below 512, a type already registered or retired. Names do not travel, so a clash between two nodes is not detected.
    - `net::message_type("x/y")` is constexpr and still a case label (store/messages.h); `routes.add` returns the type; `retire` takes the name; `net::first_user_type`, `dagda_owners_*` and `hosted_*` are gone; `sched::memory_owner("x/y")` with `budget().add_owner` once; a Budget test double must implement `add_owner`.

- **2026-12-20, the maintainer: `met` means the level's promise; Macha's short-deferred answer becomes `landed_durable`.** A deferred `replicated` write that ends short is not met (a host answers its clients on met); every landed copy durable is reported separately so Macha's batch keeps its meaning. Reason: Anghammarad's 250 relies on met meaning a majority.
- **2026-12-20, the maintainer: this session is "Dagda" on the claim board** (renamed by the maintainer; ~/.claude/claim-board.yaml is shared and not edited).
- **0.9.0 is built on Dannan 0.16.0, not 0.15.0** (the maintainer, 2026-12-20, through the coordinator; this settles the records' disagreement). Why: working mail for athenasip.org on the cluster, with Anghammarad, whose store shared across nodes needs 0.16.0's register forwarding (`agree::Registers::apply`) with Dagda linking the same Dannan; Mimir 0.3.0 assumes the same. Dagda uses none of 0.16.0's new features itself.
  - Conflicts, by reading Dannan's docs/upgrading.md "To 0.16.0" and its CHANGELOG at 6dbf085c: none in the interfaces. Dagda builds no `agree::Agreement`, implements no `dannan::Context` (so no `founding()`), has no peer-call port (no `Unanswered::refused`), no HTTP routes, no `AcceptorStore`; its simulated nodes wrap Dannan's own `TransportHooks` (sim_nodes.h:418), so `admit`, `answer_progress` and `answer_work` come with them. To watch in the trial, by behaviour: membership's gossip now counts a peer from its record's stamp and passes run in parallel (`exchange_parallel`), which moves when a member leaves the active count in the unreachable and dead-member cases; retiring sessions linger up to dead_after before closing; wire 4.
  - The plan: (1) a trial now, at 1 core on build-host-1, of develop against a fixed Dannan develop commit (copied by `git archive`, Dannan's tree untouched): release build with warnings as errors and the suite, breaks reported to Dannan before its freeze; (2) the repin on a branch once 0.16.0's API is frozen: the CMake find_package version, build-host-1's pin, CHANGELOG, docs, LLMS.yaml, the Debian dependency on libdannan; (3) the gate on the tagged 0.16.0, the minor release's matrix once.
  - The freeze Dagda needs: the parts it links (the node, Context, NodeConfig, the transport hooks and sim network, membership, status, logging, durable files, crypto) frozen before 0.9.0's release gate. Nothing of Dagda's remaining 0.9.0 work waits on it.

- **A CONTROL debt is forgotten only on a positive answer (the coordinator, 2026-12-16, agreeing to Dagda's proposal; 0.9.0).** Only when every node on the roster has answered "I do not hold it". Silence, a timeout or an error keeps the debt; a node that stays on the roster and never comes back keeps it too, until the roster drops it (forget_after). The pass asks every peer at once. The red test forces it: the writer loses its own copy, a holder is silent through the fetch, the debt survives and is paid once the holder answers. Reason: a fetch that failed says nothing about whether the object exists, and the record is the only thing that remembers the missing copy.
- **A CONTROL object this node's collector removed owes nothing (mine, 2026-12-16; the coordinator agrees, on one condition: the debt is forgotten in the step that removes the object, under the same view of heads and claims, so `CollectorOptions::control_removed` is told per object, inside its epoch and deletion mark, and not at the end of the step).** Reason: with the rule above alone, every superseded head node collected while a node is away would keep its debt until that node returns or leaves the roster (30 days), each asked of every peer every 30 s: growth with no removal, our own fault to design out. The collector removes only what no head names and no claim holds, so nothing is left to copy.
- **The DATA debt has a narrower form of the same gap, not mended in 0.9.0 (by reading, 2026-12-16):** `settle_owed` keeps a debt on silence, but takes "every peer present says no" for gone while a node is away that may hold the only copy. Repair copies DATA again from that node when it returns, which CONTROL offers do not have. After 0.9.0.
- **Register commits and the one-by-one CONTROL fetch (2026-12-16, by reading):** neither a commit nor its majority uses it: tree nodes come through `BoundedTreeNodeSource` and majority offers go out side by side, each 2.5 s at most. Only repair's claim walk and the owed-copies pass do. The pass is mended in 0.9.0, and so is the walk (2026-12-21, at the coordinator's asking; it was to be after).
- **The CONTROL sweep with no owner** (2026-12-16; written, not run). With no reachability owner nothing removes a released CONTROL object, so a register space grows for ever under a disk's limit.
  (1) `RegisterReachability` gives a CONTROL epoch while a space is open, a new one each time it is asked, its time from an injected time source; `UnionReachability` forwards it only with no owner. One epoch a sweep is enough because claims, the grace and touch guard a commit's staging; an epoch that moved only with a commit would leave a burst's last garbage.
  (2) With no owner only a CONTROL object once claimed here and now wholly released goes (`control_sweepable`, beside `data_sweepable`). One never claimed stays: a tree space that is no register space may need it.
  (3) History keeps a rooted head whole, not as a delta. A delta's replay reads the anchor's and the intermediates' tree nodes, which a sweep removes; then a second concurrent head, a merge base or an older head cannot be rebuilt after a restart (the committed head can: the checkpoint is whole). An owner's sweep has this hole today. The payload is small (root, clock, stamp) and the format does not change. A head stored as a delta before the upgrade keeps the hole; say so in the docs.
  (4) A commit that writes a node already held touches it under the object's lock, or writes it if it has gone, so a sweep cannot take it before the claim.

- **The large-object upload lifecycle lives in Dagda, in the release after 0.9.0 (the maintainer, 2026-12-16).** 0.9.0 does not grow for it. Mimir 0.3.0 waits for it and has been told. Proposal, not yet a Dagda design: mimir/build/designs/large-objects-proposal.md.
- **No ASan run of the one admission test on a branch (2026-12-16):** sanitizers are for a release or a bug hunt; 0.9.0's release matrix covers it.
- **A node's stop reports no "stop admission" (2026-12-16):** the parts stay until the node is destroyed, since a host may hold a DataAdmission that gives back into them.
- **A stage is timed on the clock its owner's pass runs on (2026-12-16),** not in real time: nothing but the root names a clock, and a stepped test then says how long a stage took exactly.
  The migration's rate needs `MigrationOptions::time` / `ManifestOptions::time` from the tool; with none, the progress lines carry no rate.
- **Threads wait for a port of Dannan's, after 0.9.0 (2026-12-16).** Dannan owns the ports and has none that makes a thread; its own IoC check lists eleven
  files as thread debt, so one port serves both. 0.9.0 is built on 0.15.0 and a port is a new minor's. The ask, in two parts. First, start a named thread and get a
  handle that asks it to stop, joins it, and does both when destroyed; `std::async` and the migration's workers fit it too. Second, the wait: Dagda's threads block at
  about 40 places on condition variables, and a simulated world can only step them if those waits go through a port as well, so the first part alone meets the IoC
  rule and does not end `run_paced`. Open in the second: a thread parked in a wait while it holds another lock would stall a world that runs one thread at a time.
  Until then the thread entries in `known()` stay, and may only shrink.
- **The IoC check lists what the library still names, by file, and the lists only shrink (2026-12-15).** Lugh's check fails on any hit, having begun with none; ours could not pass that way before threads and stage times move, and a check that waits for them guards nothing meanwhile.
- **Temporary and quarantine files take the first free number (2026-12-15),** not a time: a clock is not needed for a name, a leftover never blocks a write (a container's pid is always the same), and a quarantine never replaces an earlier one. Files set aside together share the number.
- **Only a read that began after a notice answers it (2026-12-15).** Not the epoch sampled at the read's start: a read's own merge moves the epoch, so every merging read would be stale at once. A commit, `local()` and `follow()` ask no peer, so they leave the count alone, at the cost of one more read of the peers after them when one has spoken.
- **`RegisterOptions::majority` is not recorded in the head (2026-12-15).** It binds the commits of the node that opens with it. In the form it would be a change of the bytes on disk and refuse nodes that differ, for a setting that changes nothing about what a head means. A commit short of its majority is reported with what stands here, not as a plain failure: a host that saw only a reason could not tell it from a refusal, and its next conditional write would expect the wrong version.
- **The Context's call count is owned by the node and by each call inside it (2026-12-15).** Not by the node alone: the last call out has to wake a stop that may already have seen zero and gone, so it may touch only what it keeps alive itself.
- **A head is taken once its tree is held, compared with this node's own head (2026-12-15).** Not with the common ancestor, as first planned: the own head's tree is always readable here, needs no ancestor kept, and misses nothing. A node with no head past genesis is exempt: it has nothing to lose, and would otherwise fetch a whole tree before its first read.
- 2026-12-15: **a register commit whose tree nodes only its author holds is a known fault in 0.8.6, mended first in 0.9.0** (the maintainer, relayed: "Known fault, fix in 0.9.0"). Why: it is in every release, and the mend changes commit latency and the contract, so it is no patch.
- **At the repin to Dannan 0.16.x (after 0.9.0):** drop OrderedWaits for Dannan's ClassWaits, which serves by class, then arrival (Dannan develop 0aa93652). Its `available()` answers a Fit and `wait()` loses its condition variable (Dannan's docs/upgrading.md).
- OrderedWaits (0.8.6) takes its time source from its owner with no default (2026-12-15): the IoC rule, and Dannan 0.15.0 has no steady_time_source(); it was never in a released header. The arbiters' public defaults stay in 0.8.x and go in 0.9.0.

- **The remove currency's try-lock is not bounded (2026-12-14 ~20:00Z).** The coordinator asked for a bound as a named setting; Dannan's IoMutex has only an untimed try_lock, and a bounded wait would spin. remove is idempotent, so a delete refused while a maintenance pass runs keeps everything, says why, and is asked again. Goes when Node::owner_moved() (0.9.0) lets owners use the lock-free register check.
- **The remove currency becomes a reference in 0.9.0 (the coordinator, 2026-12-14).** `Stores::currency` stays a pointer in 0.8.6 because store/*.h are installed (public); in 0.9.0 it is a reference and bare-store tests pass a never-behind fake, so null cannot be expressed (IoC: a dependency is handed in, never an optional sentinel). The window after the last ask is closed by the deletion mark under the claim stripe (claims see a marked object as absent): StoreRemove.ACommitAfterTheLastAskFindsTheCopyGoneNotClaimed, NodeHeads.ACommitNamingTheOnlyCopyMarkedForDeletionIsRefused; objects.md names retain in the naming rule.

- **A watch's unwatch fences delivery (the coordinator, 2026-12-14, for 0.8.6 as a shipped fault).** Once unwatch returns nothing more is delivered for the token, for both public watches. unwatch waits for a notice of that watch running on another thread to return, never for one it is called from. Reason: a consumer that unwatches and then frees its sink had a write after free, and caught-up broke its own contract (a second post after unwatch). Rule for consumers: "never call unwatch while holding a lock the watch's notice takes".
- **The caught-up tracker never withdraws its space watch under its own lock** (the coordinator, 2026-12-14). It retires the token under _mutex and withdraws it once released, before the entry point returns. Reason: the space watch's notice takes _mutex, so with the fenced unwatch the old order deadlocked. A late notice of a retired watch is at worst a local_moved(), which settles again and changes nothing. Gate mutex is an IoMutex: a consumer's notice may do I/O.
- **Test sinks outlive their clusters.** A case's Notices, or any sink a node posts to, is declared before the Cluster.
- **Objects::unreferenced(deadline) joins 0.9.0 (the coordinator's ruling, 2026-12-14, theirs to place).** Reason: it adds a capability and descopes nothing, and it keeps the garbage_grace rule intact because removal still goes through the instant delete (claims observed, inventory checked).
- **A failing test in a release's own package build is fixed on that release, and the tag moves (the maintainer, 2026-12-14: "None of these are good options. I expect the test fixed, for all archs, on 0.8.6"; then "Move the 0.8.6 tag").** Skipping the test, cutting 0.8.7 or shipping one architecture were all refused. The coordinator's conditions: red and tip proven, both architectures green before the public tag moves (it moves once), on both servers together, the CHANGELOG says so, the new id goes to everyone pinning the old one. Reason the case failed: a pull refused under load waited a retry on the real clock that the case's 50 steps never reached; on a stepped clock the steps outran the test cluster's 1.5 s dead_after. A fixture fault, not the library's; a library cause would have gone to the coordinator first. Also: a release tree must pass its own CI (check and docs included) before it is tagged; 0.8.6 was tagged with both red, and the moved tag carries the mend.
- **There is no Dagda 0.11.0 (the maintainer, 2026-12-14: "0.11.0 is a ghost ... tell anyone waiting on it that its 0.9.0").** Everything once named 0.11.0 is 0.9.0, carried to completion; the coordinator relayed it (Manannan, Tir ML, Anghammarad; the stopped sessions on resume). The one thing that cannot be 0.9.0 is the v20 cut (`dagda-migrate --to-v20`, the re-key): it must ship in the release after the prepare, so it is the next minor after 0.9.0, unscheduled under plan-one-minor-ahead (told the coordinator for Manannan, 2026-12-14).

- **History on the maintainer's address (the maintainer, 2026-12-14: "Yes but the addresses - do it"; tags moved too, his choice).** Every commit and tag is Tom Cully <mail@tomcully.com>; rewritten with filter-repo, trees checked identical, force-pushed with lease to both remotes. Reason: git credits are not anonymised. Map and bundle in build/.
- **A Context outlives stop (the coordinator, 2026-12-14, 0.9.0 early; 0.8.6 ships it as a known issue).** The Context is made in Node's constructor and never reset; an alive guard held while an entry touches parts, taken exclusively by stop; a stopped node answers node_stopping in each outcome; watch tokens from a counter never reset. Reason: hosts hold a Context& and crashed (Ilmarinen).
- **0.8.6 arm64 debs rebuilt once (the maintainer, 2026-12-14 15:10Z).** The failing case is the test's real-time loop, not the code; the gate passed it on the same tree. The mend is 0.9.0's (Resume here (j)), red first.

- **A call's executor outlives stop() (the coordinator, 2026-12-14 ~14:00Z).** Stopping answers every call in flight on the executor it was given (context.cpp:58-67), so a hosted system stops the node before destroying any executor it handed in. Written on every public call taking an executor (context.h, distributed_store.h) and in docs/guide/index.md, 624a817a. Why: Ilmarinen destroyed its blocking pool before store->stop() and crashed in stop; the contract was right but unwritten.
- **Close is tested like power loss (the coordinator, 2026-12-14 ~14:00Z).** A guarantee that rests on reading gets a test: a state copy at each stop step and around the clean-record write, each reopened, red once by breaking the clean record's write order. 0.9.0, after the deadline items.
- **Every call has a deadline (the coordinator, 2026-12-14 ~13:40Z).** The twelve calls of the audit (offer_control, retain_control, ensure_control_local, retain_data, retain, Claims::retain, replicate_all, erase_all, ensure_local, read/get/hydrate, has_on/valid_on, put_here/put_deferred_here; and wait's 409 probe) are all fixed in 0.9.0, none optional. Rules: (a) the caller's deadline bounds the work, not just the answer: when it passes the store work stops at its next call and frees its worker, and what was not done stays owed; (b) independent peers are asked side by side within what remains; the fetch chain in read/get/hydrate/ensure_local stays serial, under the deadline; (c) no "0 means none": ReadOptions::deadline and every new parameter default to a configured bound (today's call bound); (d) each has a forced test under a one-way cut, red first, answering by its deadline and naming what is left owed. Old forms stay, deprecated, in contract 9; CHANGELOG under 0.9.0 Fixed. Why: a store call that a cut can hold for N x minutes blocks its caller and a store worker; Ilmarinen hit it.
- **A silent holder has the next asked beside it (2026-12-16, audit item 4).** A reader with a deadline that has had no byte from a holder for half the time it had left when that holder was asked has the next holder asked, the first call left running, the first good copy winning. Not cancelled and asked again: a lone busy holder would lose the time it needed. Not all holders at once: DATA is up to an extent each. A reader with no deadline keeps the chain.
- **The deprecated forms keep their old time behaviour (2026-12-16).** The forms with a deadline go beside them; the old ones end where they did (ADeleteAskedOfASilentPeerEndsAtTheNoProgressWindow and APresenceBatchToASilentPeerEndsAtThePresenceDeadline hold them to it). Why: a caller built against them must not see a call end sooner than it was promised.

- **Part 1 order and the storage move (the coordinator, 2026-12-14 ~14:00Z):** the offer deadline first (Ilmarinen is P0; unblockers first), then the storage-half move as option A, then the check tool, then head repair's pass bounded. Option A: one `open_storage(inputs, host)` where the host is ONE interface Node implements (a StorageOpenHost), handed by reference, not loose callbacks; order unchanged; own commit, the full suite once. The offer mend: `offer(ids, deadline)`, peers side by side within what remains, ControlOffer names the peers given up on (still owed), red first under a one-way cut; the contract bump in CHANGELOG and docs/guide/upgrading.md; tell the coordinator when it lands on develop. Why: A is the only option with one place that opens storage; the offer blocks Ilmarinen.
- **Upgrade check B shape (the coordinator, 2026-12-14 ~13:40Z):** (1) the read-only open accepted, its test among the nobody cases; (2) `--space` repeatable, every unnamed state/heads directory printed "unnamed, not checked", non-zero exit unless `--allow-unnamed`; (3) a sealed name record in each space directory is REQUIRED work in 0.9.0 with v20, so the check later finds every space itself. Cause: no call lists a node's open spaces (Aonbharr's gap) and the directory name is a hash of the name; (4) Node::open's storage half is factored into one function that opens the storage parts without the network (layout, OwnFiles, StoragePool, control store, RetentionStore, ReferenceCounts, OwedCopies, the UnreferencedSince files) and returns them; Node::open calls it then the network half, the check calls it then a Replica per named space. A pure move, no change of order or behaviour, its own commit, the full suite once, then the tool. If the move is larger or riskier than a duplicate list, back to the coordinator before building either. Why: two lists kept in step by a test drift, and storage and network together in one open is what IoC separates.
- **0.8.6 is one batched patch (the coordinator, 2026-12-14 ~08:10Z):** fault 2, fault 1 backported, and the short-release lease mend, on Dannan 0.14.2. Reason: a lease left unusable after any short release on deployed daemons is a real need. Each fault red first on the candidate; Aonbharr's pair both ways; the tag waits for the maintainer's fresh yes.
- **Caught-up holders (2026-12-14, the coordinator):** the agreed roster, not the active one; every-node spaces need every active holder heard plus a heard majority of agreed holders, majority spaces a covered majority of agreed holders; unheard always named. Why: the active roster made a cut-off node vacuously caught up, and a patch must not loosen what callers rely on among live nodes.
- **0.8.6 held (the coordinator, 2026-12-14 ~06:45Z).** Aonbharr's pair showed 80ecf737 changes nothing in the deployed configuration (maintenance on): 0.8.5 passes the three heal cases there, and AChangeIsMadeToWhatThePeersHold fails on both. A 0.8.x patch is one batched patch (faults 1, 2 and the third, proven by a fresh pair both ways, red on 0.8.5) or none, all in 0.9.0, if no deployed daemon is exposed.
- **No guessed transcriptions (2026-12-14):** reproduce a peer's failure from its probe numbers, not from guesses at its harness. Why: six guessed transcriptions were green; the probe pinned it at once.

- 2026-12-14 (the maintainer, relayed by the coordinator): Ilmarinen keeps one-node acknowledgement for its pushes and documents the consequence; Dagda's majority register option (0.9.0) stays available, not imposed. Reason: the dependant's choice of durability, stated, not Dagda's to force.

- 2026-12-13, with the coordinator: **every head space feeds the collector, by declaration** (TODO/2026-12-13-space-reachability.md). A space feeds reclaim only once it declares that its values report their references; undeclared, everything it claims stays pinned. Why: turning reachability on must not delete the live forge's packs, which report no references today.
- 2026-12-13, with the coordinator: **register spaces may ask for majority acknowledgement** (`RegisterOptions::majority`, recorded in RegisterForm). Why: a finished register commit is otherwise durable on one disk only, and Manannan's serial recovery needs a majority.
- 2026-12-13: **agreement is composed by the hosted system's root from Dannan's `Context::agreement()` and `hlc()`; Dagda does not re-export it** (rule 3). Dagda owes only the durable acceptor store.
- 2026-12-13: **stage C compiles are run by this session under named claims, never by subagents.** Why: subagents share the board identity's one wait slot, so their waits cancel each other.
- **Step 2b: the store's files from the owner (2026-12-13, mine).** `store::posix_local_store_files()`, a function-static default, is removed: `LocalStore::Services::store_files` and `NodeOptions::store_files` (LocalStoreFiles&, pointer in NodeOptions) are required, and the composition root makes the PosixLocalStoreFiles. Reason: the IoC rule (no function-static defaults); it is the store's own port, so a host's root makes it as it makes the file system.
- **Step 2b: clocks and files from the owner (2026-12-13, mine, under the IoC rule; Dannan 0.15.0 removed the process-global defaults).**
  (1) Every class that writes or syncs durable files takes `dannan::storage::FileSystem&` from its owner, in its constructor or as a required Services member; SealedJournal in its constructor, its static rekey() as a parameter. (2) Clocks the same: no default anywhere, a missing one refused at construction (std::invalid_argument), never filled in. (3) NodeOptions gets required pointers `wall` (its default removed) and `files`, checked in Node's constructor; the steady clock stays the context's (`Context::time()`), since the Context has no wall clock or file system and NodeOptions is filled field by field. (4) The migrate entry points take a FileSystem& (and a wall clock where needed) from the caller. (5) The fixtures hold `dannan::test::RootPorts` and hand out its parts. (6) The work runs in stages: library, then fixtures and tools, then tests, one build cycle each. Reason: the IoC rule is absolute, and the released Dannan leaves no default to lean on.

- **0.9.0 is cut on the packaged Dannan 0.15.0 when parts 1 and 2 are done (the maintainer, relayed by the coordinator 2026-12-13 ~17:20Z:
  "They should release on 0.15 now because it exists. They wait for 0.16 if they need 0.16 features.").** No 0.16-only feature is needed;
  0.9.0 must be on 0.15.x anyway, as its node-local bridge reads `derive_local_v1`, which 0.16.0 drops. Moving to 0.16.0 is a later rebuild
  and release, when a consumer needs it (the sanitized packages wait for it, as planned). Part 2's first step (wrap2 on 0.15.0) is on the
  release path. Supersedes "0.9.0 is cut on Dannan 0.16.0" (the coordinator's own rule, withdrawn).
- **No Dagda 0.8.6: everything planned for it is "0.9.0, part 1" (the coordinator after the maintainer's question, 2026-12-13 ~16:30Z).** The bounded
  read, the guard, item 1, the maintenance-lock mend, the keeper mend, caught_up after a heal, the future-stamp refusal and the rest land on develop as
  planned (the three-commit squash, then the rest, each commit gated as agreed); no 0.8.6 tag, bump, packages or notes. After part 1, develop moves to
  Dannan 0.15.0 with DurableStore and wrap/2; 0.9.0 is cut once, when the whole gate passes, on the coordinator's fresh yes. A live fault that cannot wait
  goes to the coordinator for a patch decision. Reason: every consumer waiting on Dagda waits on 0.9.0; Ilmarinen 0.1.1 is gated on 0.8.5; the live
  nodes take Dagda again only at the Dannan 0.15 restart. Supersedes "0.8.6 stays on Dannan 0.14 as a patch" wherever it stands.
- **The squash lands in three commits (the coordinator, 2026-12-13 ~14:35Z).** (1) The read-by-majority core (settle_heads/HeadSurvey,
  read_by_majority, Space::converged_by_majority, the claim on a majority's view, their tests; nothing restore-specific), its reds named in
  the report. (2) The bounded read d7311503, changed only where the rebase forces, its two forced tests red without it on top of (1). (3) The
  rest of the guard; then item 1 and the maintenance-lock mend, each its own commit. Each builds and passes the suite alone; counts for (1)
  and (2) from one run each. Reason: the bounded read is woven into the read path (1) restructures; a port onto develop's old read_group would
  be a second implementation thrown away when the guard lands. Supersedes "the bounded read lands first".
  Done in `build/wt-squash` (feature/squash): 95a4a056 (1; the restored-node lease case left to (3)), f9b95883 (2; the rebase forced
  dropping the guard's not_taken/_compared bookkeeping, and D's claim test moves to (3) because it cannot pass before the refresh mend).
- **A lease operation's warming refresh is not queued ahead of it (the coordinator, 2026-12-13 ~15:00Z).** Cause: keeper acquire,
  take_over and release (keeper.cpp:105, :112, :121) call records.read(), which queues refresh() (head_records.cpp:73) on the single spaces
  worker ahead of the join, bounded by survey_call alone; with survey_call over half the deadline the claim's time point passes while it
  waits. The refresh changes no answer. Mend, with (B) in commit (3): those three read the cached record without a refresh, used only to
  start the operation, never to decide it, a comment at each site. Forced cases: cache free and majority held -> the acquire refuses with
  the majority's reasons; the claim test at survey 8 s, deadline 10 s: red now (seen: the store's completion did not arrive), green with
  the mend, red with (B)'s time point taken out; all three named in the report. In item 1: a host-triggered refresh gets its own named
  bound, single-flight per space (one queued or running), a refresh cut short counted in status; forced test: N host reads then a lease
  operation whose time point, from acceptance, is met.
- **Condition 1 means writes (the coordinator, 2026-12-13 ~15:10Z).** A cached record never makes or refuses a write; the three answers that
  write nothing (held, held_elsewhere, waiting; keeper.cpp:48-67, :148-156) stay on the cache as today, and carry their evidence: from the
  cache, the record's stamp (the Lease), and its age by the node's clock, added to Acquisition here. A stale held_elsewhere is a liveness
  cost, not a safety one: said in the docs beside the absence window. Every acquire through a majority read is not part of this mend. D's
  claim test moves to commit 3; its red on top of commit 2 is the one named.
- **One time point per host operation on the spaces worker (the coordinator, 2026-12-13).** The bound is the earlier of the caller's deadline and a
  named per-operation option; past it the operation refuses with why, counted in status. Reason: a release holds the single worker for
  survey_call + majority_offer_call + survey_call (7.5 s at the defaults) whatever the caller asked. Kept whole, not split across worker jobs,
  so the job contract stands. In the guard work after (A) and (B).
- **No host call waits on a maintenance pass (the coordinator, 2026-12-13).** The accessors come off `Node::_maintenance_mutex`, each with a
  written reason; reachability keeps a narrower lock, never one held across network; the repair pass gets a time point (a named option, why
  and a count). Reason: a repair pass holds that lock for broken heads x peers x call_deadline, and host calls take it. Its own commit after item 1.
- **Forced tests wait on conditions only (the coordinator, 2026-12-13).** A real-time wait ends on its event, exists to turn a hang into a named
  failure, and its expiry is always the failure; the logic runs on the stepped clock.

- **0.9.0 = DurableStore v2 + wrap/2, on Dannan 0.15.0 exactly (the coordinator, 2026-12-13); 0.15.0 is served, checked on arm64 and amd64: build against the packaged libdannan-dev 0.15.0, pinned exactly.** Reason: Manannan 0.6, Ath and Aonbharr need both and repin once;
  Part 1 lands first on Dannan 0.14, then develop moves to 0.15.0; no 0.8.6 patch (ruled ~16:30Z). v20 prepare and the remaining PQ work stay in 0.9.0, after part 2, before the gate ("Keep both").
- **The bounded converged read (2026-12-13, under the coordinator's ruling).** The decisions taken in code: a short view is cached and labelled
  (`SpaceView::short_why`), so readers queued behind take its answer (single-flight); it stays current until news past the remote generation heard at read time, or
  view_ttl. No merge and no founding start on a short read or past the time point. A mutation refuses a short read (`HeadsNotReady`). The own-head fallback on a failed
  read is labelled and counted too (`converged_short`). Reconcile and founding publishes are bounded as commits. Reason: the ruling's conditions 2 and 3 (nothing writes on
  a short read; a short read says so), and one time point per read keeps the one spaces worker held at most survey_call per read.
- **A lease claim's majority read ends at half the caller's deadline (2026-12-13, design detail of the accepted guard mend).** `HeadLeaseRecords::join` reads by
  `now + deadline/2` on the injected clock and keeps the rest for the commit. Reason: a short read then answers `failed` with each node named before the join's own deadline answers
  join_late, which would hide why; the commit keeps time to land. A release reads its own node's view (`converged()`), needing no majority.
- **The caught-up after a heal is Dagda's, placed after the guard (the coordinator, 2026-12-13).** Aonbharr's fresh `caught_up` on a healed member answering false at 25 s is
  within the contract, so a Dagda fault; it goes right after the guard, before the import and compaction mend. A finished false fills `why` (each holder behind with its generation, each
  unheard). If the cause is the tracker's backoff, the cause is mended (a fresh query or membership event asks at once), never the schedule shortened.
- **No admin module for Dagda (the maintainer, through the coordinator, 2026-12-13).** Each hosted system shows its own store in its own admin; tir-admin-ui takes
  Dannan's components instead. The common admin shape is the coordinator's `TODO/2026-12-13-admin-plugins.md`. The 0.9.0 part 1 order is unchanged.
- **Item 2's shape (2026-12-13, mine, within the accepted design).** The refusal's logger comes in through `RegisterOptions::logger`, an optional as the hlc pointer is, filled by
  `registers().open`: no function-static default (IoC). A register map serves one space, because the mutation must name its space in the refusal; `spec()` under a second name throws.
  Leases get no refusal: their expiry is wall time, not an HLC stamp.
- **No lowering of Dannan's clock ceiling, ever (the maintainer, through Dannan, 2026-12-13: "Do not add it").** Reason: lowering it could let a node reissue a (stamp, node) it already used, in any hosted
  system. A node whose ceiling is ahead waits for real time or rejoins under a new identity. `dagda-restamp` reads the ceiling (Dannan's `read_clock_ceiling`, or names `dannan-custody ceiling` where it is
  sealed) and never calls a space clear while this node's ceiling is ahead.
- **Designs for 0.9.0 part 1 items 2 to 4 accepted (the coordinator, 2026-12-13)**, with the remap's room, the tool's stamp at or below the wall, and mutual refusal between rewritten and unrewritten holders
  (`TODO/2026-12-13-future-stamp.md`, tests 1 to 12). Then the import-and-compaction mend after item 2, with its scoped, deadline-bounded mark.

- **The future stamp: refuse, with a way out (the maintainer, relayed by the coordinator 2026-12-13).** 0.9.0 part 1 carries, in order:
  1. The restore guard.
  2. The future-stamp refusal. When an opened register space's highest stamp is further ahead than the clock admits, a commit to that space is refused with a typed
     error naming the space and the distance, an error log line and a status key.
  3. The rewrite tool. With the space's nodes stopped, it rewrites the space's registers under right stamps, keeping register order. It refuses while any node holds the
     store's lock.
  4. The upgrade check, option B (the real open over an overlay). Open takes packs O_RDONLY first (local_store.cpp:709), and the check prints each register space's highest
     stamp beside the wall clock.

  Then the author-chain test, the survey-cost clock and the writer-loss harm, as already ordered. The designs for 2 to 4 go to the coordinator before code, with tests
  from the harms:
  - a stored head a year ahead, a right clock, one commit and two peers: the commit is refused and nothing is acknowledged;
  - after the tool has run, the same commit is accepted by both peers;
  - register order is kept across the rewrite;
  - the tool is refused against a running daemon.

  Why: an acknowledged write that no peer takes is the restore fault's harm again, and the tool is the way out that refusal needs (`TODO/2026-12-11-hybrid-clock.md`).
  Also accepted: G9 medium (holders per commit), G3 large after holders (options (a) to (c) to the maintainer at its design), the extent-size answers, G1's design to the
  maintainer after the staged hold, ExactVersion until 0.9.0.

- **The maintainer's answers at 0.8.5's staging (2026-12-13):** (1) the maintainer signs and uploads 0.8.5 themselves. (2) The `pull_request` trigger is dropped from `ci.yml`: hosted CI runs on the push
  to develop and main only, so a pull request costs no matrix run. (3) **A register commit takes a number of holders the caller asks for** (1 is today's behaviour, majority one choice), with the count in
  the evidence and "stands here, short of the holders" told apart from "refused". Why: Lir's wills and Aonbharr's G9 need it, and it is a hole by the project's own evidence rule, not one project's ask.
  Designed after 0.9.0 part 1 and DurableStore. (4) **Range erase is a general feature:** one atomic change whatever its span, composing with upserts in one commit. Designed in the same place; Ath builds on a fake until then.

- **The DurableStore contract's second version: the interface gains the crypto suite and a queue bound** (2026-12-13, answering the coordinator's five points). Why: P0 requires the AEAD and the KDF
  through Dannan's port, which exists only from Dannan 0.15.0; and keeps waiting for the disk had no bound, growth with no removal under a hard limit (the maintainer's rule of 2026-12-10).

- **DurableStore after 0.9.0 part 1, in its own release, ahead of wrap2, register-gc and the lease work** (the coordinator, 2026-12-13, from its decision of 2026-12-10 and the maintainer's ruling that DurableStore
  is built next). Why: Mimir's live nodes hold every key in memory and tomcully.com needs persistent storage now. Its contract goes to Mimir and the coordinator first, straight after the 0.8.5 tag.
- **A test that races the real clock is unpaced for 0.8.5, and the clock goes behind a port in 0.9.0 part 1** (the coordinator, 2026-12-13). Why: the case tests a debt outliving a quiet pass, not pacing; the survey's
  cost read from the real clock is a clock named outside the root, against the IoC rule, and the pacing gets its own forced test with `share` at its real value.
- **A head held without its tree goes into 0.8.5's notes as a known limit, its mend into 0.9.0 part 1 with a forced test first** (the coordinator, 2026-12-13). Why: a register commit is answered from its writer
  alone and only the tree-less lease space counts a majority, so no acknowledgement counts a node lacking the tree; the harm is the reader's refusals, which 0.9.0 part 1 stops.

Each still governs; reopened only by asking.

- **A test runs once (the maintainer, 2026-12-11):** "brute force 1000 run testing is poor engineering and will not be tolerated". A race or a crash is found by reading and shown by a test that forces the order or the failure,
  red without the mend and green with it. Where it cannot be forced, the missing seam is the work. No loops over seeds, no `--gtest_repeat`, no soak.
- **The gate has one run with `-fsigned-char` on a Pi, from 0.9.0 part 1 (2026-12-11, the coordinator):** Dannan 0.9.0 to 0.14.2 can lose data where `char` is signed. Dagda's own code was read for the same mistake and has none;
  `harness_macha.cpp` is read when next touched. For 0.8.5 the hosted x86-64 suite on the tagged commit stands in. DurableStore ships only on a Dannan with that mend.
- **A register space releases only what a commit has proved to be a space's own author (2026-12-11, 0.8.5, accepted):** the proof is a peer's own commit read as a head, never history, and never holds up an open.
  Why: no list of node ids can be whole, since ids are forgotten and changed. The price: a quiet peer's garbage waits after a restart. The fallback (own authors only) is not needed.
- **0.9.0 part 1 makes no wire change for a copy left unclaimed (2026-12-11, the coordinator):** it is garbage kept, not data lost; documented.
- **A receiver's fence gets the grant beside the record, not inside it (2026-12-11, `feature/lease-records`):** `EpochFence::admit` and
  `observe` take a `GrantId`; `Lease` gains no field. Why: the record's bytes do not carry the grant, so a field there would be lost in silence
  by every encode. A record observed without its grant teaches the epoch alone.
- **A space moved from Macha takes a new author at its first commit, once (2026-12-11; accepted by the coordinator):** its author record has no past authors, and neither has 0.5.0's
  record of a node id, so nothing on disk tells them apart. A new author costs some garbage kept; going on with the old one could release what is in use.
- **0.8.5 comes before DurableStore (2026-12-10, the coordinator):** repair's blockage stays on released code (6 copies of 9 after 307 s), and both
  its fixes concern lost or missing copies, so they do not wait for a larger release.
- **0.8.4 ships with the collector's gap documented, and the next release closes it (2026-12-10, the coordinator):** it is older than 0.8.4,
  found by reading and never seen, and needs an object past the 30-day grace; a fix would have reopened a passed gate.
- **A commit's holders will be a number asked for per commit (recommended, not agreed; 2026-12-10):** a majority is counted over the nodes seen
  as active, so a split side can shrink to itself and still be one.
- **CI was skipped on ed245c4 (2026-12-10):** a push to main runs the sanitizers, which run once for a release only, and that
  commit changed the packaging workflow alone.
- **Head convergence has its own thread, and a cut peer is paid for once a round (2026-12-10):** a wait of the survey's or of one
  space's must not hold another's convergence; a longer shared set-aside would outlive the heal.
- **A merge owes its claims on peers to the replicator, as a mutation does (2026-12-10; changes H22's order):** they were made
  before the merge was offered, under the space's locks, up to 30 s on a peer cut off after the survey. A mutation's head can
  already reach a peer before its claims, and a failure there was only logged, so nothing is lost.
- **A heal's documented bound is not stretched to cover a timer (2026-12-10):** the wait is found and fixed instead.
- **Superseded 2026-12-21 (c): a lease's majority counts the agreed members.** Was, 2026-12-10: a lease's majority stays that of the active nodes, so both sides of a split longer than `dead_after` can
  hold one name. Why: the lease is a soft claim by design, fenced by its epoch, and counting every member instead would
  stop leases wherever most nodes are down. A host that needs the minority refused uses Dannan's agreement with
  `DurableStore`. `docs/guide/leases.md` says so, on `feature/durable-store`.
- 2026-12-10: `founder` is the host's explicit word, off by default. Why: `heads` is on and `joiner` off by default, so
  deriving it from them would turn a host's silence into a wrong not_found, which a host may take for a deletion. Unset,
  the read stays unavailable, as before; `joiner` overrides it.
- 2026-12-10, DurableStore, with Dannan: the last synced sequence is noted when idle, in two copies. Why not call every
  dropped tail lost: recovery needs a majority of the slot's replicas ready, so a power cut that dropped a tail
  everywhere would lock the cluster for good. Why not in the log: one bad sector would take the keep and its note.
- 2026-12-10, **Intel packages again** (the maintainer, by the coordinator): "we need intel versions of all the packages -
  and all the versions of all the packages". 0.8.2 has no amd64 debs and is in the first batch (Lugh's x86-64 job needs
  it). Built on GitHub's runners (the maintainer's answer) by `deb.yml`, started by hand for a version, amd64 only, from
  the tag or its `deb/<version>` branch; arm64 stays on a Pi and does not wait for it. The order is the coordinator's
  `intel-packages-order.md`. Replaces "releases build arm64 only", below.
- 2026-12-10, standing order (the maintainer, by the coordinator): "Before any release, LLMS.yaml MUST be updated and
  rationalised." No tag, patches included, until it is read whole against the release's code, docs and packages, corrected,
  cut of what repeats a document it can point to, validated and committed; the release report says so. No gate is rerun
  for it. It names another project only if that project's repository is public. 0.8.4 is the first under it.
- 2026-12-10, standing order (the maintainer, by the coordinator): `LLMS.yaml` in the repository root, to
  `../LLMS.yaml/docs/specification.md`, validated before it is committed, changed in the same commit as anything it
  describes; no commands, instructions, secrets, private addresses, host names or absolute paths. Steps:
  `../lir-develop-cluster/build/llms-yaml-order.md`. First in the release after 0.8.3; no release or gate for it alone.
  Schema improvements found on the way go to the LLMS.yaml session as they are found (what, a real example, who would
  use it); until the maintainer has reviewed one, a field of ours begins with `x-`.
  It refers, it does not contain: one interface entry per contract, pointing at the header or page that lists its members;
  a missing page is a gap for this plan, not text for the file. A size limit is coming.
- 2026-12-10, the maintainer (to Mimir, 15:55Z; confirmed by the coordinator): "Dagda builds it next":
  `agree::DurableStore` comes after 0.8.3 and before Manannan's pair and 0.9.0, on the 0.8.x line against Dannan
  0.14.1, values kept whole (cap 256 MiB). Replaces "AcceptorStore: wait for Kvasir". Why: tomcully.com's only live
  store is in memory on three nodes.
- 2026-12-10, DurableStore, with Mimir: values over 4 MiB are chunk frames under one commit frame (a vote must not
  depend on the object store, nor one frame be 256 MiB); an empty store with no marker votes only if the host says
  `fresh` (a node coming from `MemoryStore` has voted); a failed sync stops the store until it is reopened (the file
  is unknown after it); damage before acknowledged data is lost state, never a silent truncation. It implements
  `records()`, so the slot advert is right after a start.

**How work runs**
- **Membership is Dannan's and Dagda's; no consumer keeps its own** (the maintainer, 2026-12-08, relayed by Mimir via
  the coordinator). Consumers follow the replica set Dannan's placement names. Why: one membership for the stack.
  Dagda already places objects and heads through Dannan's placement and keeps no membership of its own; its registers
  and heads converge by merge, not consensus, so a change of set needs no intersecting quorums. Mimir's node admission
  is Dannan's, a thin policy over `Agreement::transfer()` (Mimir, 2026-12-08): Dagda has no part in it.
  The maintainer moved it into Dannan 0.15.0 (2026-12-08, via the coordinator), with atomic commit across replica
  sets; 0.15.0 grows and lands later, so 0.9.0's gate (after 0.15.0's tag) waits longer. Nothing of Dagda's depends
  on it: repair already follows placement, a joining node is caught up by repair, and retirement (item 5) drains
  through Dagda's own repair and demotion.
- **Mimir holds values whole in DurableStore (in 0.9.0; there is no 0.11.0), at most 256 MiB** (the maintainer, 2026-12-08, relayed by
  Mimir). Why: one store shape; Mimir caps its values to fit. The value-less form (2026-11-20) drops from 0.9.0's
  design.
- **0.8.3 is the post-heal convergence fix alone, ahead of wrap2 and 0.9.0** (the coordinator, 2026-12-08). Why: Lir's
  client-id handover fails on it; a lone fix lets every consumer take it as a patch.
- **No dates or estimates; tag when the gate passes; report only when finished or blocked** (the coordinator,
  2026-12-03). Why: dates slipped and cost more than they told.
- **Ilmarinen's live faults come first; it deploys from branch builds** (2026-12-03). Why: an operational Ilmarinen
  cluster is the stack's goal.
- **Talk to Ilmarinen, Manannan, Dannan, Macha, Ath and Aonbharr directly; the coordinator for milestones, blockers
  and the maintainer's actions.** Why: the coordinator's order.
- **Gates** (the maintainer, 2026-12-01): the full matrix (ASan, UBSan, TSan, fuzz, coverage, tidy, package) only for
  a minor, once; a finding rechecked by the one configuration that found it; a patch or branch gets a Release build
  and the suite on a Pi. A new Dannan only at a minor or for a fix it carries. Why: test once.
- **A gate of record skips nothing** (2026-12-06): the Pi gate sets `DAGDA_MACHA_FIXTURES`; any skip beyond the 3
  permission cases fails, and those 3 rerun unprivileged. Macha's fixtures never go to hosted CI. Why: 71 skips hid
  cases that could run.
- **A Pi job starts only after its claim is granted**; claim only the cores `-j` uses, nice 19, release at the end.
  Why: a refused claim's job once ran on another session's cores.
- **A test that races a backoff steps an injected clock, never a longer real wait.** Why: a cause fix, not a mask.
- **Every push also goes to forge** (git.tomcully.com), `--all` and `--tags`, never force or `--mirror`. Why: the
  maintainer keeps a copy of every branch there.
- **Commit and push as needed; a minor or patch is tagged by Dagda when its full gate passes, the tag reported to the
  coordinator and the debs staged to tomcully-apt/incoming; majors, main and remote deletes are the maintainer's**
  (2026-11-30; tags confirmed directly by the maintainer, 2026-12-07). Why: releases waited on him for no reason.
- **A feature is built only if two hosted systems need it; never reshape Dagda for one** (2026-11-20, 2026-11-30).
  Why: Dagda is general, with Macha, Lir and Lugh first class (2026-11-13).

- **Dependencies are linked, never built from their sources** (the maintainer, 2026-12-07): installed packages
  through `find_package`, pinned; no vendoring, FetchContent, ExternalProject or submodules; the stack's from the
  tomcully apt repository or a sibling's prefix (`DANNAN_PREFIX`) when a pin is ahead of apt. Sanitizer builds use
  sanitized debs only ("Sanitized debs only"): Dannan's and Dagda's; until they are on apt, the sanitizer steps
  build the sibling from its tag, and switch when they land. The harness's Macha half, which built Macha's sources, is retired
  (his ruling). Why: one copy of each project, the packages consumers really get.

- **Cluster priority is Dannan, Ilmarinen, Dagda, Manannan; releases build arm64 only, with no hosted CI (replaced 2026-12-10, above); Tir ML
  holds 1 core a node** (the maintainer, relayed by the coordinator, 2026-12-07). Why: P0 leads, and the Pis are
  the build machines. Release steps drop amd64 and build their debs on a Pi; finished debs are staged to
  tomcully-apt/incoming.

**P0 and layout v20**
- **The node-local bridge (the maintainer, 2026-12-07):** on Dannan 0.15.0, 0.9.0 opens and writes its ledgers and
  node-local head spaces under `derive_local_v1` (HKDF-SHA256), logging a WARN at start as the store key's bridge does;
  `dagda-migrate --to-v20` re-seals them under `derive_local` (HKDF-SHA384) in the pass it already makes, so the cut
  runs on Dannan 0.15.x (0.16.0 drops `derive_local_v1`). Why: one rewrite of the state, no new start path, and no
  wider exposure than the store key's bridge in the same window.
- **P0, post-quantum crypto, outranks all but a live fault:** every algorithm behind Dannan's ports, adapters chosen
  in the root; ML-KEM, ML-DSA, SLH-DSA, hybrids, 256-bit symmetric, OpenSSL 3.5, nothing hand-rolled; classical kept
  as adapters, RSA never selected. Why: the maintainer's directive, not countermandable.
- **Post-quantum is never weakened:** wrap/2 is hybrid only with no wrap/1 path; classical only on an external
  connection that forces it, as a named `crypto::Relaxation`; Dagda declares none. Why: "You shall not weaken PCE for
  brevity or compatibility."
- **Node takes its crypto ports by constructor** (a `WrapSuite` of references); no `Context::crypto()`. Why: a
  Context handing out the Suite is a service locator.
- **Domain v1's storage key is the root's**, taken by `shared_ptr`, null refused. Why: IoC, and Dannan's cluster key
  v2 drops the v1 derivation.
- **The wrap advert names the key by digest; peers fetch the key over Dannan's per-node request path**, checked
  against the digest; the certificate is the handshake's (`Nodes::certificate`), not sent again. Why: a record caps
  an advert at 1024 bytes and the hybrid key is 1216; the handshake already proved the certificate.
- **Every SHA-256 moves to SHA-384 as layout v20**, through Dannan's Hash port chosen in Node; Macha v18 reads stay
  SHA-256. Why: P0's 256-bit strength.
- **v20 migrates in place:** prepare online in the last v19 minor (0.9.0), cut offline in a later release (forced; the two must not share a release),
  contract 9; hosted systems rewrite stored ids through `Objects::migrated_id` after the cut; nothing written in
  prepare; the map kept until each consumer's `migration_done()`. Why: Ilmarinen's live data, one rewrite.
- **The cut re-keys the store** under `v2.derive("dagda/storage/2", 32)`; the node's root stops loading v1 at the
  cut, only `dagda-migrate --reverse` loads it after, refused once `migration_done()`. The backend key check folds
  into v20. Why: a key from the SHA-256 master is not on P0's algorithms, and v20 rewrites every marker anyway.
- **Ath's piece names stay SHA-256 in Ath's extent map; Ath never assumes an ObjectId's form** (2026-12-06). Why:
  both rulings stand without exempting anything from P0.
- **Contract 8 is CONTROL owed copies and the CONTROL count; v20 is contract 9.** Why: the contract version is one
  integer, and only a new number refuses a library without the count.
- **Shared libraries, ABI kept across patches, symbols hidden** (2026-12-06), at 0.9.0: `-fvisibility=hidden`,
  `DAGDA_EXPORT` from a hand-written `dagda/export.h` shared with the fixtures, the `exports` check over
  `tools/exports.txt`, abidiff of each patch against the minor's last tag, SONAME and CMake compatibility to
  major.minor. Until then the exact-version SONAME stands. Why: as Dannan's (rule 4).

**Store design**
- **Dagda runs the GC always; no client of Dagda ever runs its own collector** (the maintainer, 2026-12-07, relayed
  by tir-ml; passed to every session using Dagda). Register spaces feed the collector through Dagda's own provider
  over their named objects, always run and unioned with an owner's (his ruling: "Space provider, unioned"). Why:
  the register-map design meant refs to keep objects, and a hosted system with no provider collected nothing.
- **Node retirement** (the maintainer, 2026-12-07; `2026-12-07-retire-and-edge.md`): hosting, serving and membership
  are separate roles, and retirement removes only canonical hosting. A node that stays behaves exactly as one that
  joined with `hosts_extents = false`, with no former-host state. Safe to retire means nothing here is canonical-only
  across the whole node; the node signals it and can be asked remotely (admin identity), the check never moving data.
  Surplus copies go into the cache when they fit, else are deleted. Unreferenced objects count as collectable only
  when the collector would take them, and are hinted to it, never judged by a second collector. Leases are handed
  over before leaving. Why: retiring hardware is every hosted system's need, and a node retired from hosting may
  still serve as a cache or edge.
- **Acknowledgement levels are the stack's**: ephemeral, persisted, decided, replicated; `ack_level`; Dagda's durable
  stays beside them; agreement is Dannan's, Dagda builds no consensus (2026-11-15).
- **CONTROL owed copies**: a CONTROL claim or offer short of its scope owes the rest, paid on a member's return and at
  `owed_retry`, never at the write. Why: an object written alone was single-copy for ever.
- **A node accepts a peer's head only holding every tree node it introduced** (`Space::hold_introduced`). Why: each
  tree node is then on the commit's majority.
- **A majority offer sets a peer aside only for a stall; a history push is bounded by no progress**, and
  `Node::stop` answers the exchanges' calls before joining maintenance. Why: 0.6.0's hosted CI faults.
- **Caught up is a view whose clock covers the clocks its active peers hold for the space, found by survey**; adverts
  carry slow facts only (2026-11-20).
- **Repair is one queue ordered by copies left, diff only, with the offer handshake at transfer; idle repair uses the
  whole link** (2026-11-16 to 19; `2026-11-16-repair-redesign.md`).
- **A node with no inventory published keeps the copy.** A read whose owners are spent asks the active peers.
- **One layout, v19, for every domain; v18 lives only in `dagda-migrate`**, which works in place, resumes after a
  crash, needs no 2x storage, and runs only when asked: a node finding v18 refuses to start and names it.
- **Claims are released by the collector against the owner's head; the instant delete releases only claims the
  caller's clock dominates; the collector's wait is per domain; maintenance runs in the node.**
- **Key wrap and scope:** domain keys sealed to each member's wrap key, domain and member in the AAD; writes carry
  principal and prefix, checked by every storing replica through `Identity::verify`.
- **Ingest is Macha's**: Dagda holds no ingest, torrent or import code (`ContractIncludeDirection.TheLibraryNamesNoIngest`).
- **A genuine Macha defect is fixed in Macha first**; Dagda deviates only after telling the Macha session.
- **Bound from Dannan's plan:** Dagda is a peer hosted system linking Dannan; heads calls the owner's merge, never
  merges itself; head spaces take `replicas: N` at `open()`; ordered execution is `Registration.ordered`; store
  figures travel as Dannan adverts.

## Decision (the coordinator at the maintainer's word, 2026-12-13 ~16:20Z): versions wait for a fresh yes

No tag, version bump, release, package build or staging, or version announcement without asking the coordinator and a fresh yes given when the
work is done; this covers versions already planned or approved (0.9.0). Work, gates and test runs go on. When a version seems due, say what
it carries and why it can't fold into a later one. Supersedes the
standing "tag minors and patches on a passed gate" autonomy.
