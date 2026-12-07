# Dagda - Active Work

Last updated: 2026-12-06. `COMPLETED.md` is the record.

## Resume here (2026-12-06)

**In progress:**
- **0.8.0's matrix, once**, on develop c5919c8 (contract 8, Dannan 0.14.0), Pi steps with Macha's fixtures
  (`DAGDA_MACHA_FIXTURES=/root/macha-fixtures`; any skip beyond the 3 permission cases fails, and those 3 rerun as
  nobody). Passed on build node A: Release and ASan+UBSan (each 1303 ran, 1300 passed, the 3 passed unprivileged); TSan
  (1301 ran, 1298 passed, the 3 passed as nobody, the two lock-heavy cases 2 of 2, no ThreadSanitizer warnings).
  Coverage on build node C: 1303 ran, 1300 passed, the 3 skipped by design; 94.0% of lines, 96.1% of functions. Tidy on
  build node C: 189 files, no findings. Docs on build node C: Doxygen, warnings as errors, clean. Check (header blocks and
  clang-format) on a worktree at c5919c8: clean. Package: building in a trixie container on build node C from develop
  3b26d71 (`build/deb-in-trixie.sh`, the deb workflow's steps; log `/root/dagda-080-package.log`). Then the
  result to the coordinator, asking whether 0.8.0 is cut from develop 3b26d71 (the test-only flake fix to
  `HeadsExchange.FailedConvergenceRetriesOncePerBurstOfEvents`). The tag is the maintainer's.
- **P0, wrap/2** on `feature/wrap2` (pushed at 04a817e; design `TODO/2026-12-06-wrap2.md`), against Dannan
  `feature/crypto-ports`. Committed: the hybrid wrap, `domain::WrapSuite`, `test::CryptoRoot`, the advert by digest,
  the key fetch (eedb927); the cluster key v2 change (6d73852: domain v1's `StorageKey` made by the root from the
  file loaded as v1, taken by `shared_ptr` and refused when null; the v1 pin 5763...cb21) and `object_payload_owner`
  (04a817e), gated on build node B (1310 ran, 1307 passed, the 3 permission cases passed unprivileged); Dannan told.
  Then 148658a: `storage_key_label_v2` pinned to Dannan's v2 answer, and the bridge WARN
  (`NodeSeams.AStoreOnTheBridgeKeyWarnsOnceAndNamesTheMigration`, shown failing first on build node B; suite 1312 ran,
  1308 passed, the 3 permission cases passed unprivileged, the one test-side failure fixed and NodeSeams rerun).
  Next, for 0.9.0 on Dannan 0.15.0, the last v19 minor (the v20 design, "The store key" and "Order of work" 3): the
  advert on ML-DSA-65 (after Dannan's identity step 2); v20's derivations as known-answer vectors (step 2: the ids
  landed at 54d7f77, `LayoutV20Ids.*`, suite on build node B 1317 ran, 1314 passed, the 3 permission cases passed
  unprivileged; the record hash, tree boundary, trie and checksums come with the formats); the prepare phase (the old-to-new map, its exchange, v20-ready in
  health); hidden symbols, the export check, abidiff. ABI, in the tree uncommitted: `tools/ci.sh abi` (Dannan's
  abidiff step ported: base the minor's last tag or `DAGDA_ABI_BASE`, both sides RelWithDebInfo on `DANNAN_TAG`,
  `--ignore-soname` while the old SONAME is the whole version) and `tools/abi-suppressions.ini` (std::, boost::).
  Dannan's plan, its step (5) of 0.15.0, not yet written (Dannan, 2026-12-07): a hand-written `dagda/export.h`
  defining `DAGDA_EXPORT` as `__attribute__((visibility("default")))` on classes and free functions in installed
  headers; `-fvisibility=hidden -fvisibility-inlines-hidden`; a ci.sh `exports` step, `nm -DC --defined-only` against
  `tools/exports.txt` (anchored EREs over demangled names, `#` comments); fixtures use the same macro. Annotator
  `build/annotate_exports.py` (dry run marks 571 declarations in 94 headers; not applied). Then SONAME, package and
  CMake compatibility to major.minor (`SameMinorVersion`). Then the cut as the next minor, contract 9: v20 formats and
  wire, `dagda-migrate --to-v20` re-keying as it re-ids, the root's v1 load ending at `migration_done()`, and a
  post-cut node starting with no v1 key.
- **IoC rule** (`~/.claude/CLAUDE.md`): the audit went to the coordinator (12 items; no IoC check test yet, port
  Lugh's). Items 2-6, 8 and 9 are fixed in the lease-secret step; the rest after the mission, with the 3 permission
  cases moved onto the file-system port's fake. Dagda's `CLAUDE.md` line "The only process global is the io
  context" goes with the fixes. **Item 13** (Ilmarinen's finding through the coordinator, 2026-12-06): Dagda's own
  threads and timers (spaces, maintenance, worker pools) run on real time, so `test::run_paced`
  (`dagda/test/fixtures/sim_nodes.h:39-64`) holds a simulated world to real time and every simulated deadline costs
  its length in wall time, in Dagda's suite and every consumer's (Ilmarinen: 69 tests of 543 take 298.6 s of 308.7 s).
  Fix: Dagda's threads and timers behind injected executor and clock ports, stepped by the test. It folds in Next's
  "Dagda's own threads and disk onto the SimNodes world's schedule". Dagda's own cost (0.8.0's Release log on
  build node A): SimStore 22.6 s directly; 182 tests of 1303 take 355 s of 461 s, of which about 60 s is the migration's
  real disk work, and the rest sits on the cluster fixture's real-time threads (an upper bound, not measured).

**Next, in order:** (1) any live fault from Ilmarinen; (2) 0.8.0's matrix; (3) wrap/2 to 0.9.0 as above;
(4) the lease-bound secret for Manannan (`TODO/2026-12-01-lease-secret.md`, on the hybrid KEM and the fetch);
(5) "Next" below.

**Waiting on others:** Ilmarinen, the forge token file (`<home>`; until it
exists nothing is pushed to `forge`); Dannan, identity step 2; the maintainer, under
"Waiting on the maintainer".

**Open:** the pool's `seals` (`dagda/store/storage_pool.cpp:1401-1419` sums every field but `seals`); the SimStore
majority-split case (`build/sim_store_majority_split.cpp.txt`) is to be rerun before Ilmarinen relies on it.
Cleanup when done: build node C's `/root/macha-fixtures-check`, `/root/dagda-080`, `/root/dagda-c5919c8.tar.gz` once
0.8.0 is tagged; build node E's `/root/dagda-dev`, `/root/dagda-wrap2`, `/root/node.cpp.keep`; build node A's and build node B's
`/root/dagda-wrap2` (and build node B's `/root/bridge-tests.tar`) once wrap/2 lands.

**Working rules now** (each under Decisions): no dates or estimates, report only when finished or blocked; Ilmarinen's
live faults first; talk to Ilmarinen, Manannan, Dannan, Macha, Ath and Aonbharr directly, the coordinator only for a
milestone, a blocker or the maintainer's action; at the ~170k hook rationalise TODO and docs and carry on.

## Start here (a fresh session)

1. Read "Resume here", then "Next".
2. A failure the Macha session reports in a Dagda release still comes first: test first, gated on a Pi, and the
   commit sent back.
3. Then "Next" in order.

Work goes on `develop` or a feature branch from it, squashed onto `develop` as one commit when gated. Merge and push
as needed; releases (tags, main) are the maintainer's. Nothing is running on the Pis unless the board says so
(`claims_list`).

Gates (the maintainer, 2026-12-01, `CLAUDE-STYLE-2026.md` under Tests):
- The full local matrix (ASan, UBSan, TSan, fuzz, coverage, tidy, package) runs only for a minor release (x.y.0), and
  once. A finding is checked by the one configuration that found it, never by rerunning the matrix.
- A patch release (x.y.z) or a branch gets a release build and the suite on the cluster.
- **Sanitizers: releases only, once per release.** Only as part of cutting a release; reruns only to fix what that
  run shows, and a bug hunt. Hosted CI runs them only on the push to main that cuts a release, read when it ends,
  never watched.
- Move to a new Dannan only at a minor release, or for a fix it carries. A Dannan patch release never re-gates Dagda.
- Long jobs run in the background with one wake-up at the end; the claim is released the moment the step ends.

## Where it stands

- **0.4.0, tagged 2026-11-23** (main `e90b0ba`, on Dannan 0.11.1). Debs published. Macha keys on it by version.
- **0.5.0, tagged 2026-11-29** (main `13ae9ff`, on Dannan 0.12.2): D6 registers, D5 head-backed leases, majority
  commits, reads at a named head, SimNodes, the docs gate. Debs published 2026-12-01. Macha 0.97.0 and Lugh 0.7.0
  build against them.
- **0.5.1, tagged 2026-12-02** (main 9f72886) (Dannan 0.13.0): the audit's bounds, Ilmarinen's
  findings, owner reads (contract 4), the TimeWait fix through Dannan 0.13.0. Gated on build node E (1257 ran, 1185 passed,
  71 skipped) and hosted CI green on main. Record: `COMPLETED.md`, 2026-12-02.
- **0.6.0, tagged 2026-12-03** (main 93e947c, on Dannan 0.13.0, contract version 7): owed copies and the copy
  count, the caught-up signal, finding 1, lease release and take-over, store health checks. Never published.
- **0.6.1, tagged 2026-12-03** (main 833e9ea): 0.6.0 with the SimStore test fix; replaces it. Debs staged.
- **0.7.0, tagged 2026-12-06** (main 06bae9c, on Dannan 0.14.0 and Boost 1.92.0): matrix in `COMPLETED.md`. Its
  debs were never built (the stop test failed the deb run); 0.7.1 replaces it.
- **0.7.1, published 2026-12-06** (0.7.0 with the stop test fixed): libdagda0.7.1, libdagda-dev, dagda-tools for
  arm64 and amd64, on libdannan0.14 0.14.0, seen in apt from build node C.
- build node E cannot run clang-19 TSan (47-bit VMA); use another Pi for a TSan bug hunt.

## Next (in order)

1. **Any failure Macha's suite or its rehearsals find in Dagda**, first.
2. **P0 crypto, then layout v20** ("Resume here").
3. **Then, in order:**
   - **Aonbharr's asks** (ranked after P0 and the Ilmarinen mission by the maintainer, 2026-12-06; the full requests
     are `../aonbharr/TODO/2026-12-06-requests.md`, "Dagda"): G6 first, merge concurrent remote reads of one id under
     the cache (today each `hydrate` caller fetches, `distributed_store.cpp:934-941`); G1+G2, large objects as extent
     manifests with a streamed writer and ranged reads (Macha, Ilmarinen's LFS and Aonbharr each cut extents today),
     design to the maintainer first. Ilmarinen's two requirements: the writer may refuse the object after the last
     byte (a digest that doesn't match), and a refused or abandoned write leaves nothing claimed; the stream never
     buffers the whole object (LFS objects run to 2 GiB). Whether Macha's extents come through Ath's data layer
     instead is to settle with Ath; G5, measure a million-entry register space and state a bound; G3, a
     cluster-decided RegisterExpect (`heads/register_map.h:142-144`), options to the maintainer, Aonbharr answers
     If-Match 501 until then;
   - **Ath's collection point** (the maintainer's ruling, through Ath, 2026-12-06: each Ath filesystem is its own
     Dagda domain, Ath its single reachability provider): the provider's head and claim clock, a point Ath can trust
     for collection, so a piece committed metadata names is never collected. After 0.8.0 and wrap/2; the port shape
     goes to Ath before building (Ath builds against a fake meanwhile);
   - **the durable AcceptorStore**, beside Dannan's `agree::MemoryStore` under its interface; waiting on Kvasir's
     answers (`TODO/2026-12-01-acceptor-store.md`). Kvasir's step 4 also waits on Dannan 0.14.0;
   - **the lease-bound secret** for Manannan (`TODO/2026-12-01-lease-secret.md`; the maintainer confirmed it
     2026-11-30, Manannan's Decision 19). The secret is sealed by AES-256-GCM under a fresh data key; that key is
     wrapped to the holder's wrap/2 key (hybrid KEM, fetched by `WrapKeys::fetch`) at the lease epoch, and split k-of-n by Shamir to custodians, each checking the lease
     before it returns its share. Too few shares leaves a parked "needs re-entry" floor. On revocation the key is
     rotated and re-split. Defaults n = min(members, 5), k = n/2 + 1. The secret is never printed or logged, every
     listed property is tested, and no RSA is used anywhere;
   - the rest of the docs backfill, most-used first: `Context` and the contract versions, heads, durability and
     AckLevel, then repair;
   - the notifying TimeSource for the TSan stalls (Dannan 0.12.0), and `dagda.spaces` readiness;
   - D9 logs (Lir QoS 1/2, Lugh P8.7, AthenaSIP's call records, a log keyed by time, newest first; Lir's offline
     queue: a log's identity is (stream key, dot)), D1/D2 placement, per space (Lir, Lugh, Kvasir; Ilmarinen's shard
     spaces are its unit of placement), and contract v2 (Mimir stage 5). AthenaSIP's requirements
     (`../athenasip/TODO/2026-11-23-dagda-requirements.md`) add a second user to TTL, sum-merged counters and the
     time-scanned log;
   - Dagda's own threads and disk onto the SimNodes world's schedule and `test::sim::Disk`, so a seed replays exactly
     (with IoC item 13, "Resume here");
   - FetchContent consumability beside a FetchContent'd Dannan;
   - config: YAML is the source of truth; flags and environment variables override any key through
     `dannan::config`. For `dagda-tools`, when their config is next touched;
   - then D-5 (parallel head replication) and D-2's interim (tombstone maturity on Dannan's hybrid clock).
4. **Kept from earlier plans, not yet scheduled:**
   - Coverage (the maintainer, 2026-11-20: about 100%). 0.6.0's figure: 94.0% of lines, 96.2% of functions (build node E,
     the matrix); the gaps are a backlog, and each feature lands covered.
   - The stack's converged plan (the coordinator's `TODO/2026-11-20-cluster-stack-placement.md`, "Dagda", items
     1-13): retire and drain; the catalogue's admitted readers; a set-aside head never dropped silently; Space taking
     Macha's short-file fix (below) and a heads migration for Macha; `DataWorkContext` co-owning its counters; group
     commit generalised; raw syncs through `storage::FileSystem`; keep owning what Macha aliases.
   - Dannan reuse not yet checked off (from the 0.10.0 read): `RetryPolicy::unbounded` for the hand-built policies
     (`heads/exchange.cpp`, `store/availability.cpp`); Dannan's durable directory syncs for Dagda's own;
     `test::RecordingSink` for `test/fixtures/ledger.h`; `encoding::hex`; fuzz targets for Dagda's decoders;
     `test::SteppedTime(poll)` for the cluster fixture's `CoarseTime`. Verify each against the code before doing it.
   - Outcome/Fault and AckLevel mapping agreed with Dannan for 0.11.0 (`COMPLETED.md` archive of 2026-12-02 has the
     whole mapping): Dagda's public results become `Outcome<T>` in a minor of their own.
   - **Space follows Macha's short-file rules** (b0b037c), test first, after `test_a_set_aside_head_leaves_the_view`:
     `cache_record` never moves the view off a record covering this node's latest commit; the sole usable head
     displaces a cached record not in its past; a view-ordering contract in clocks for `watch()` and
     `current_generation()`. Then tell Lugh and Lir that `covers()` compares a view with what they wrote.
   - **Power-cut cases for `dagda-migrate`**: raw syncs through Dannan's `storage::FileSystem`, directory syncs into
     parents, then cases on Dannan's simulated disk that drop unsynced writes at each step.
   - The rest of harness phase 2; the slow-disk run (device-mapper delay over a loop file on one Pi, a note on the
     board); the pool's TimedLock; slices 2 to 5 and the follower's lag (Lugh P8.5), paused.
   - Open in D5's design (`TODO/2026-11-23-head-backed-leases.md`, case 5): a release names no epoch yet. Check it
     against lease-release when that lands.

## Waiting on the maintainer

- Deleting the landed remote branches (refused by this session's permissions): `git push origin --delete patch-0.7.1
  feature/owed-copies feature/convergence-bound feature/stalled-heal`.
- 0.8.0's tag, once its matrix passes.

In Macha's list, and Dagda follows: the remaining design defects there (the torrent merge, the fence on actions
under a claim, the local barrier's deadline, wall versus steady ages, the policy disagreement loop, O(state) per
delta, wire-sized allocations, reload ignoring `write_copies`, the I/O and control reserves).

**Written down so it is not lost (the maintainer, 2026-11-05):** two metadata behaviours heads keeps as Macha's for now,
to change later as a deliberate step, in Macha first: a mutation that changes nothing still commits its clock
(`metadata_manager.cpp:1919` unreachable); a policy commit carries no dot (`:1376`), so after truncation only a
merge can collapse it.

## How work runs

- **No builds, tests or benches on the Mac.** Linux gates run on the shared Pis over ssh:
  - Claim on the board first (`claims_list`, then `claim_take` with only the cores the job's `-j` uses and an honest
    end). No claim is held without a live process (the maintainer): release the moment a job ends or fails.
  - nice 19 and ionice idle.
  - **No preferred node** (the maintainer, 2026-11-23): take whichever Pi has the cores free now. Never queue for
    one because it holds a warm tree or an earlier build: copy the tree there and build from scratch, installing
    any missing tool or -dev package (1 core, `nice -n 19 apt-get install -y`, a board note naming it and the Pi).
    Only a job that must run on one machine (a service there, or TSan with clang 19 on build node A) names it, in the
    claim's job text.
  - Read a claim's outcome before starting its job; a take can be refused (the queue, a reservation).
  - When no machine has the cores, `claim-board wait --any --cores N --job ... --for 90m` as a background command;
    never poll.
- **Where things are on the Pis** (wiped to bare OS 2026-11-18; toolchains back: GCC 14, clang 19, cmake, ninja,
  Boost 1.83, OpenSSL, GoogleTest 1.16):
  - `/root/dagda-031` on node-d (plain and ASan) and node-a (TSan): 0.3.1's gate, each with its Dannan 0.9.2 prefix
    and `macha-fixtures`. `/root/dagda-030` (0.3.0's) on node-c and node-a; `/root/dagda-idle` (node-a) and
    `/root/dagda-stream` (node-d) built trees with Dannan prefixes, reusable for incremental builds.
  - The harness on node-b and node-a (and node-c): `/root/harness/build-tip` and `build-030`, links into
    `/root/dagda-*`.
  - **Macha's fixtures:** on those Pis, and the only copy off them in `build/pi-logs/macha-fixtures`.
  - **node-b and node-a `~/deps`:** the Macha session's builds; not Dagda's to touch.
  - **node-d:** 4 GB, builds at `-j2`; left out of benchmarks until the maintainer says.
  - All on WiFi, kernel 6.18.62-v8-va48+, 4K pages; all report past under-voltage.
- **Shipping a commit:** `git archive --format=tar.gz -o build/<name>.tar.gz <commit>` (Dannan's tag the same way
  from `../dannan`), copied with rsync; a gate script like `build/pi-release031.sh` writes `status.txt` (and stops
  with no runs if the build fails: a failed build leaves the old binary). Start it detached in a subshell so the ssh
  returns: `ssh -n host 'cd dir && (setsid nohup sh x.sh > x.out 2>&1 < /dev/null &)'`. Wait on a marker line with a
  background `until ssh -n ... grep -q marker; do sleep 120; done`. Extract a later archive over a built tree with
  `tar -m`, or make sees nothing newer.
- **Test-first is shown on the Pi:** build at the commit that adds the cases and see them fail, then build the fix
  and run the whole suite once. No rerun without a named reason. Sanitizers only for a release or to hunt one named
  bug.
- **Measurements are like for like:** old binaries against new in one session, the link recorded each round.
  `TRACE=1` runs find mechanisms and are never figures (`build/harness/holder_align.py` lines up a trace by wall).
- **Local tools:** the hook blocks grep, sed, awk, head, tail and cat over local files. Use basemind (`code` mode
  grep, outline, find) and the Read tool; a remote grep over ssh is fine.
- **The other sessions:**
  - **Macha Server:** the port; it receives every gated commit and sends Dagda-caused failures with their mechanism.
  - **Dannan:** the network layer; Dagda never edits `../dannan`, `../macha`, `../lugh` or `../lir`.
  - The maintainer's relayed words come through them, but a commit, tag or push waits for the maintainer's own word in this session. A
    Macha defect is sent to the Macha session before Dagda deviates from Macha's behaviour.

## Open

- The heap aborts in the opt-in delete stress case (no mechanism found; no stress runs, the maintainer 2026-11-09).
- The `mutex lock failed` abort of one 2026-11-05 macOS TSan run.
- Dagda's four-reader local reads come out in two clusters (about 344 MB/s twice in six runs, else 363-407), where
  Macha's sit at 379-388 bar one outlier; the off-CPU profile shows no wait of Dagda's own.
- The pool's `get` stopping at the first backend's empty answer: Macha's, kept.
- The trie pins aged on the node's time source where Macha reads the real clock (the same on live nodes).
- The Pis' under-voltage under heavy builds: their supplies are the maintainer's to look at.
- The store's journal lines: what still differs from Macha's is in `2026-11-12-journal-mapping.md`, section 8.
- Everything only the port can show: Macha's merge hash for hash, delta replay through Macha's codec, end to end,
  performance against the baselines, a real state started, reliability over time.

## The goal

The maintainer, 2026-11-13: "It needs to support Macha, Lir, and Lugh and not as afterthoughts", and to the stack: Dannan and
Dagda "support Macha, Lugh and Lir as first class citizens. This was the purpose of splitting out the technologies."
Macha's port still loses nothing: the question for Macha stays the maintainer's of 2026-11-06, "does Macha move onto Dagda with
no change in data, functionality, reliability and performance?", answered Yes with nothing attached, proven on its
nodes; the Macha session reviews, builds the port, and pauses it for a defect Dagda must fix with tests.

## Decisions

**2026-12-06 (the maintainer, directly or through the coordinator):**
- **The v20 cut re-keys the store** under `v2.derive("dagda/storage/2", 32)` (HKDF-SHA384 over the SHA-384 master), in
  the pass that re-ids each object; contract 9 unchanged, CONTROL counts the same. The running node's root stops
  loading v1 at the cut; only `dagda-migrate --reverse` loads it after, in its own root with a WARN, refused once
  `migration_done()` is true; the release after deletes the v1 path. A test shows a post-cut node starts with no v1
  key. Why: a store sealed under a key from the SHA-256 master is not on P0's algorithms; Dannan pins the same v2
  answer. Design: `TODO/2026-12-06-layout-v20.md`, "The store key".
- **Domain v1's storage key is the root's**: `dagda::Node` takes it by `shared_ptr` and refuses a null one; no
  component derives it. Why: IoC, and Dannan's cluster key v2 drops the v1 derivation from its API.
- **A job on a Pi starts only after its claim is granted** (this session's rule, after a refused claim's job ran for
  ten seconds on Manannan's cores): the claim and the job are never sent together.
- **A gate of record skips nothing** (the coordinator, 2026-12-06). The Pi gate copies Macha's fixtures and sets
  `DAGDA_MACHA_FIXTURES`; its count is the one of record; the set never goes to hosted CI. The 3 permission cases run
  again as nobody when the suite ran as root, on the Pis and in hosted CI, until they fail through the file-system
  port's fake (IoC queue). Why: 71 skips hid cases that could run; all 71 pass when allowed. `tools/ci.sh` fails a
  fixture run on any skip; a skip count above 0 on the Pi gate is a failure.
- **0.7.1 tagged by this session** on the maintainer's word through the coordinator ("Tag and push 0.7.1").
- **CONTROL owed copies, as designed**: a CONTROL claim or offer short of its scope owes the rest, paid as members
  return under the same dot, with a CONTROL copy count; test first, a contract minor after 0.7.1. Why: a CONTROL
  object written alone was single-copy for ever, for every hosted system (Ilmarinen's check 7).
- **Contract 8 is CONTROL owed copies and the CONTROL copy count; v20 moves to 9.** Why: the contract version is one
  integer with no minors (`context.h:67-75`); a hosted system that relies on the CONTROL count must be refused by a
  library without it, and only a new number does that. Answering CONTROL ids through `Objects::copies` under 7
  would give a 0.7.x library's silent zero instead. v20 is a plan with nothing built against it, so its renumber is
  text only. The coordinator preferred a minor of 7 and left the choice to this session.
- **Order**: CONTROL owed copies first because nothing blocks them; P0 crypto pre-empts them the moment Dannan's
  adapters land. Why: P0 outranks all but a live fault, but it is waiting, and idling helps nobody.
- **0.7.0 tagged by this session** on the maintainer's answer ("Merge to main and tag"); main fast-forwarded to 06bae9c.
- **A test that races a backoff steps an injected clock, never a longer real wait** (the coordinator, on 0.7.1): the
  cause goes to the coordinator before the fix, the 15 s and the assertions stay; 0.7.1's tag is the maintainer's,
  through the coordinator. Why: a cause fix, not a mask, and maintenance's clock is injected (no IoC breach).
- **P0, post-quantum crypto, outranks everything but a live fault:** every algorithm behind ports, adapters chosen in
  the root, classical kept as adapters and RSA never selected; ML-KEM, ML-DSA, SLH-DSA where it fits, hybrids where a
  protocol defines one, 256-bit symmetric; OpenSSL 3.5 provides, nothing hand-rolled. Dannan owns the ports; Dagda
  consumes them. Why: the maintainer's directive, which cannot be countermanded.
- **Post-quantum is never weakened** (the maintainer, through Dannan): no classical fallback in anything run or served
  (wrap/2 is hybrid only, no wrap/1 path); classical only on a connection to an external system that forces it, each
  a named `crypto::Relaxation` in the root (accepted by default, refusable in config, one WARN per use). Dagda has no
  such connection, so declares none (told Dannan). Why: "You shall not weaken PCE for brevity or compatibility."
- **v20 migrates in place** (the maintainer, "Migrate in place"): prepare online in a last v19 minor, cut offline
  at Dannan 0.15.0's restart; the storage key's HKDF folds into v20; contract 9 (was 8, renumbered 2026-12-06) with the frozen floor raised;
  hosted systems rewrite their stored ids through `Objects::migrated_id`. Why: Ilmarinen's live data, one rewrite.
- **Consumers rewrite their ids after the cut** (the coordinator's option (a), settled with Ilmarinen): nothing written
  in prepare; the map kept after the cut until each consumer's `migration_done()`; claims migrate through it. Why: an
  object written in prepare gets a v19 id the cut re-hashes.
- **The backend key check (item 5) folds into v20.** Why (the coordinator): HMAC-SHA256 is already quantum-safe, and
  v20 rewrites every marker anyway, so doing it first would rewrite them twice.
- **Every SHA-256 in Dagda moves to SHA-384 as layout v20** (object ids and content addresses, domain ids, head
  records and trees, the trie, blind digests, local formats, migration manifests), with a v19-to-v20 migration built
  like v18-to-v19; the hash behind Dannan's Hash port, chosen in Node; Macha v18 reads stay SHA-256; after the wrap,
  the advert signature and HKDF/HMAC. The plan goes to the coordinator before any building. Why: P0's 256-bit
  strength, and every Dagda store in the stack moves.
- **The wrap advert names the key by digest; peers fetch the key from the node** (settled with Dannan): `dagda.wrap`
  is the KEM id, the hash id and the SHA-384 digest, unsigned; the key and certificate come over Dannan's per-node
  request path, whose handshake authenticates the node, checked against the digest. Why: a record caps an advert at
  1024 bytes, the hybrid key alone is 1216, a record is not signed by its node, and about 7 KB in every record would
  cost every hosted system. The wrap record keeps its signature, since it travels through the store.
- **Shared libraries, the ABI kept across patches, symbols hidden by default** (the maintainer, through the
  coordinator, 2026-12-06; chosen over static linking for Dagda as for Dannan). For 0.9.0 on Dannan 0.15.0:
  `-fvisibility=hidden` and `-fvisibility-inlines-hidden`, `DAGDA_EXPORT` on the public interface (installed headers
  and what the installed fixtures need), a check that fails on any symbol exported outside the list, abidiff of each
  patch against the previous tag, and the SONAME, package and CMake compatibility moved to major.minor
  (SameMinorVersion), all at 0.9.0 (the coordinator accepted this plan). Until then the exact-version SONAME stands.
  Today: shared, SONAME the whole version, ExactVersion, default visibility, no ABI check. The form follows
  Dannan's (rule 4; Dannan, 2026-12-07): hand-written `dagda/export.h`, one macro for library and fixtures, the
  `exports` step over `tools/exports.txt`, and the `abi` step as Dannan's.
- **v20 goes ahead unchanged for Ath** (the maintainer chose option (a), through Ath, 2026-12-06): Ath's piece name
  stays the plain SHA-256 of its bytes, kept in Ath's extent map beside the opaque Dagda ObjectId it is read by; Ath
  never assumes an ObjectId's length or form (Ath 8dac285). Why: Ath's naming ruling and v20's SHA-384 ids both
  stand without exempting anything from P0.
- **Every push also goes to git.tomcully.com** (the maintainer, confirmed to this session 2026-12-06): remote `forge`,
  `git push forge --all && git push forge --tags` after each push to origin, never force or `--mirror`; the token
  file comes from Ilmarinen. Why: the maintainer keeps a copy of every repository and branch there.
- **The fetch carries only the KEM key; the certificate is the handshake's** (this session, 2026-12-06, while
  building): `WrapKeys::fetch` returns `Nodes::certificate(node)` beside the key. Why: that certificate is the one
  Dannan's handshake proved and checked against the CA, and a node reachable for the fetch has been met; sending it
  again adds bytes and nothing checked. A node met only by cluster key has none, so what it wraps cannot be
  verified.
- **Node takes its crypto ports by constructor** (Dannan): a `WrapSuite` of references, filled by the root from the
  Suite it gives Dannan; no `Context::crypto()`. Why: a Context that hands out the Suite is a service locator.
- **The IoC rule**, audited now and fixed after the mission, except where a step rewrites the code (the lease-secret
  step takes items 2-6, 8 and 9). Why: the maintainer's order, "audit now, fix after".

**2026-12-03 (the maintainer, directly or through the coordinator):**
- **No dates:** tags are not scheduled; work until done, tag when the gate passes; no estimates or target dates;
  report only when something is finished or blocked. Why: dates kept slipping and cost more than they told.
- **The mission first:** Ilmarinen deploys from Dagda's branch builds without waiting for a tag; any fault on its
  live nodes comes first; the gate stays the established rules. Why: an operational Ilmarinen cluster is the
  stack's goal, and Dagda was its blocker.
- **0.6.0 tagged by this session** on the maintainer's answer ("Merge to main and tag"), main fast-forwarded; the
  debs through hosted CI's deb workflow, which the maintainer asked for ("We'll need the package too").
- **0.6.0 is never published; 0.6.1 replaces it** (the maintainer, through the coordinator, then "Tag when green"):
  0.6.0 plus only the two CI fixes, a patch gate (release build and the suite on the cluster, sanitizers left to
  hosted CI unwatched). Why: Manannan will not ship on a majority write that can skip a healed peer, and its 0.5.0
  debs wait on a Dagda 0.6.x in apt.
- **Dannan 0.14.0 is Dagda's next release**, ahead of all else but live faults: the control-starvation fix changes
  installed types, so it is a Dannan minor on the stack's Boost 1.92.0, and Dagda's move is a minor (0.7.0).
- **A history push's transfers are bounded by no progress at `survey_call`**, and a peer that answers nothing is set
  aside for `dead_after`; **`Node::stop` answers the exchanges' calls before joining maintenance** (law 4). Why: a
  peer cut off mid-push held maintenance, and with it the space's mutation lock and the stop, for `call_deadline`
  (0.6.0's hosted CI). A large entry still moving keeps its full deadline.
- **A majority offer asks a peer set aside only for a stall.** Why: the stalled mark outlived a heal and a commit
  skipped the healed peer (0.6.0's hosted CI).
- **The context rule of 2026-12-01 is removed**: auto-compaction at 200k; the ~170k hook asks to rationalise TODO
  and docs; do it and carry on.
- **Design, this session's, within the maintainer's goals:** a node answers a peer's acceptance only holding every
  tree node the head introduced over its parent (finding 1d; `Space::hold_introduced`), so each tree node is on the
  majority of the commit that wrote it. Owed copies are paid on a member's return and at `owed_retry`, never at the
  write itself (it raced the write's own calls); `DistributedStoreOptions::owed_copies` (default on) lets repair's
  cases test repair alone.

**The maintainer, 2026-11-20, on the short file** (relayed by Macha, "this is a Dagda problem. Assist Dagda to diagnose and fix
it"; then in this session): Dagda leads the diagnosis, and designs the fix and its failing tests. The Macha session
makes every change in its own tree, and Dagda reviews the diff. `../macha` stays read-only here.
- R1 reproduced it on a single fresh 0.94.2 node: r1/big/f0.bin at 95,420,416 of 100,663,296 bytes, a linear
  history, no peer.
- Hypothesis, unproven: a stale snapshot is adopted after a mid-write commit.
- The decisive run, asked of Macha: R1's load on a fresh 0.95.1 node (b0b037c).
- **Result: a second mechanism.** Round 8 on 0.95.1 committed r1/big/f18.bin short (99,090,432 of 100,663,296), and
  b0b037c's no-path line fired.
  - Reading (Macha's, agreed here): the reverse race. `replay_data_quantum`'s commit moves the view to G2, and the
    refresh adopts it during `journal_data_published`'s fsync, before `base = G2`. `adopt_entry` sees the content
    differ on a dirty inode and detaches it. The view covers `published_dot`, so b0b037c lets it through.
  - Fix shape (Dagda's choice): an inode with a data publication in flight is never replaced by an adoption; it is
    deferred to the next refresh. b0b037c's guard is kept.
  - Asked of Macha: a second seam between `commit()` and `base` for a deterministic failing case, the f18 frame trace
    from r8's evidence, then nine single-node rounds on the fix.

**The maintainer, 2026-11-20, in this repository's session:** the cutover is no longer Dagda's concern: "Macha keys on version
for cutover, it's no longer your problem"; "Cutover has ceased to be your concern." This supersedes 2026-11-18's
"work on nothing else": Macha builds on 0.3.2 by version, and Dagda's queue and the hosted systems' asks are open
again. On Louhi's asks (a new hosted system: its records in an every-node head space under `louhi/`, on 0.3.2):
**a node is caught up when its view's clock covers the clocks its active peers advertise for the space**, not a
timer or a flag. Context v2 reads and prefix listings, and FetchContent beside a fetched Dannan, are ordinary work.
Then, the same day, three answers:
- **The durable AcceptorStore** for `dannan::agree` goes in Dagda's next release, as relayed by Louhi.
- **Peers' heads for caught up come from a survey** of the peers holding the space, not an advert. The ruling of
  2026-11-13 stands: adverts carry slow facts only.
- **A feature is built if Louhi and at least one other project need it.** In Louhi's session: "Dagda only does
  this if other projects that use Dagda can use this feature."
  - So the ruled register map (D6) comes into the next release: Lir's retained, Lugh's JWKS, the catalogue and the
    leases use it.
  - Its two possible additions, an owner's ordering stamp and a per-record value-merge hook, go in only if Lir or
    Lugh needs one (asked).

The rulings of 2026-11-13 and 2026-11-14 are in the design's "Ruled" section; those below stand where it does not
supersede them.

**The maintainer, 2026-11-18 and 19, in this repository's session:** a read whose ranked owners and fallbacks are spent asks
the active peers without the extents advert (chosen over a test-only fix in Macha); then "yes, go": commit the fix,
run the release sanitizers, merge, cut `0.3.0` for Macha's deploy, tell the Macha session. Nothing pushed. On the
large rejoin, the fix where a reply that leaves ids sends the next fetch at once ("yes"), and "clean things up":
the merged local branches deleted (`feature/bench`, `feature/dannan-070`, `feature/macha-store-gaps`,
`feature/read-memory`, `feature/slice1`, `release/0.2.0`, which the tag keeps), `build/` cut from 10.2 GB to 0.76 GB
(the Mac build and sanitizer trees, bundles, the bench's stores; every log, script and note kept). Then, (b) having
measured no faster because the joiner kept to `idle_bandwidth_fraction` 0.5: **"Let idle repair use the link"**:
with nothing of a higher class present, repair's credit accrues at the whole link estimate; the fraction applies
only while one is, and the duty share still holds repair's turns. The option keeps its name for Macha's mapping.
Asked after: 0.3.1 "Wait"; the migration's power-cut cases (syncs through Dannan's `storage::FileSystem`, cases on
its simulated disk) "after the cutover as planned".

**The maintainer, 2026-11-18:** the Macha move to Dagda only, until ready for the cutover on live-a and live-b (above). Agreed
among the three sessions the same day: the cutover deploys on Dannan 0.9.2. The Macha session agreed that Dagda fixes
the arbiter's lost wake in Dagda (Macha's arbiter goes at the cutover) and chose its shape: wake when the refusal can
end, never poll.

**The maintainer, 2026-11-16, directly: repair is redesigned, not patched.** On a reserved share of the 16-call budget and on
push and pull taking turns: "We're not building a toy or playing least-effort whack a mole here. What's the
correct, performant way to do it?" To the design (one queue of transfers ordered by copies left, the survey keeping
who holds what, each copy moved once, a window of transfers against the byte credit, the call count gone, a
benchmark first): "yes, I think we can do that." The design and its stages: `TODO/2026-11-16-repair-redesign.md`.
Macha's live nodes keep today's repair until the cutover; the rule below that a Macha defect is fixed in Macha
first is set aside for this, as Macha's store is deleted on its port branch.
Asked the same day, two answers. **The offer is allowed**: a holder may ask an owner which ids it wants before
sending bytes, as a handshake at the moment of transfer; the diff stays the only way repair finds what to do
("repair is diff only" otherwise stands). **The benchmark's link is the real one between two Pis**, both claimed
whole and their interface shaped, as the harness plan first said, not one Pi's loopback.
Then, the link measured (WiFi, 0.78 MB/s): **the two Pis on the WiFi as it is, unshaped**, with the sizes cut
about tenfold so a run takes minutes; the link's rate and round trip recorded before each round.
Asked again that evening, four answers. **`0.2.0` stays held**: Lugh waits; nothing changes in "Macha first".
**The slow-disk run is wanted**: set up the device-mapper delay target on one Pi when one is free, over a loop
file, with a note on the board. **The benchmark's controller goes in the repository**, under `tools/harness`.
**The instant delete on a node with no inventory: ask Lugh and Lir first**, then it comes back to him.
Both answered (Lugh: it does not arise, it writes no DATA objects; Lir: keep the copy, it needs no space back at
once), and the maintainer ruled: **a node with no inventory published keeps the copy**, as one with an incomplete inventory
does; a test-first fix ahead of repair's stage 3. Raised by Lir on the way and closed in Lir by the maintainer the same
evening: two messages never share a large payload's object (each object begins with its message's dot), so the
instant delete releasing every claim its clock dominates costs Lir nothing, and Dagda's contract is unchanged.

**The maintainer, 2026-11-17.** To stage 3's regression under a viewer and the fix recommended (a holder offers only what
the step will send; a promised pull is looked at each second), before stage 4: "Yes." Built and measured.
Relayed by the Macha session the night before: `offer_bytes` and `in_flight` join Macha's /status repair section
at the cutover, announced to Core and every client with the other cutover API changes.

**The maintainer, 2026-11-15:** acknowledgement levels are the stack's standard: ephemeral, persisted, decided (Dannan's
agreement), replicated (a majority of the replication set); the setting is `ack_level`; Dagda's durable stays beside
them until the maintainer says otherwise. Agreement waits for Dannan: Dagda builds no consensus or stand-in. The header tagline is
"Dagda - The Distributed Object Store".

**The maintainer, 2026-11-05, later, to the Macha session and relayed by it; where it differs from the list below,
this is the later word:**
- The real migration on a second copy, the there-and-back and the live-b rehearsal are dropped for now: "No drop
  that, I'll decide later." Nothing in the plan may wait on them. **Decided later:** The maintainer had a rehearsal run on a copy
  of live-a's state on 2026-11-12 (COMPLETED.md), and on 2026-11-14 made "the migration rehearsal on copies of real
  state" one of the gates before the flag day (Macha's `TODO/2026-11-14-port-rewrites.md`, "The gates").
- Old-code removal in Macha comes first, "right now, before anything else": found as a tree, `mutate()` and the
  migration tool out, genesis no longer decoded inline, inline encoders and decoders out, legacy authority out.
  Then 0.92.6 (the four exceptions, the `followed` table fix, predicates retired), then baselines, then Dagda's work
  on that, then an independent review by fresh agents, which is the gate. So Macha's code is not frozen at
  `cac5998` or `808fa0f`, and Dagda's baseline moves with each commit Macha sends.
- Dagda builds nothing on legacy forms: SM5 to SM13, SM15, SM18, `required == 0` and the inline map are going.
- Dannan's generic class admission is required before stage one.

**The maintainer, 2026-11-05, directly, in answer to the outstanding questions:**
- **The cutover is in stages, as many stops as needed.** "Honestly we don't need to be so worried about a Flag
  Day. We've control over the entire cluster, its availability isn't critical." First stage: the store, the
  reachability provider and the lease template, with Macha's loop still running. Later stage: heads, the metadata
  migration and Dagda's loop together. Two disk events are fine. Each stage moves on as soon as its tests pass;
  there is no calendar soak. This supersedes "one flag day".
- **The loop:** Macha's pass runs a Macha node until heads move at 8c, calling Dagda's stages as steps; then
  Dagda's. Dagda's own loop serves a Dagda-only node meanwhile, off through `automatic = false`.
- **`<state>/metadata/` is migrated on disk at 8c**, so everything meets the one layout then.
- **The cluster key may be copied to this machine for tests**, "but keep it out of the repo, obviously".
- **The rehearsal:** the Macha session, in place on live-b. Custody from a systemd credential. One state
  directory, Macha's `state_path`.
- **Macha 0.92.6, a freeze exception:** the three stop and delete findings, and the inventory walk's stop check.
- **Read errors, fixed in both now:** a read failing on I/O keeps the object; only a record that reads and fails
  to open is removed.
- **No storage online:** ready, but degraded, in both, so a node does not crash-loop on its startup timeout.
- **Predicates:** retired in Macha after the freeze, not moved.
- **Heads keeps Macha's commit behaviours for now**, written down under "Waiting on the maintainer".
- **Pushed** `develop` and `main`, and the real run on a second copy of live-a's state is to go ahead.

(the maintainer, 2026-11-05) live-a runs Dagda's Linux tests, under one scratch directory at lowest
priority. Relayed by the Macha session: replan from Macha's `00861dd`, as above.

(the maintainer, 2026-11-04 night, relayed by the Macha session) Macha's tests keep pinning
the torrent bytes and are the port gate; Dagda pins only the template on its
neutral record and holds no torrent code. The reverse migration is kept but gates
nothing: a node may be migrated before there-and-back is proven. A migration keeps
its per-record open, so rot is listed; skipping it was not ruled on. The port is
two cutovers: Macha on Dannan's transport with its own store, a soak, then the disk
migration. A Macha case whose subject becomes Dagda's may be retired against a named
`dagda_tests` case, mapped case by case; everything Macha-visible stays. Macha
0.92.3 has the defect fixes; the tree-native merge and the fixtures follow its two
open P0s.

(the maintainer, 2026-11-04 night, relayed by the Macha session) **A genuine Macha
defect is fixed in Macha first, and the libraries match Macha's fixed
behaviour.** Dagda's fixes to the five LocalStore races, the claim
check-then-delete windows and the repair list identity stand, and Macha
adopts them. No further deviation on the grounds of a Macha defect without
sending it to the Macha session first. Where a fix changes a format or an
answer, the maintainer rules on it in Macha and Dagda takes the result.

The maintainer's, to the Dagda session, 2026-11-03 night:

- **Dagda replaces Macha's DHT** by extracting how Macha's store works and
  generalising it. ~~Macha's needs come first; Lugh's and Lir's are
  generalisations.~~ Superseded 2026-11-13: the three are first-class.
- **Move the store code** from Macha into Dagda and generalise it in
  place, bearing in mind it runs on Dannan: Macha's transport, crypto,
  durable files, logging and time give way to Dannan's as it arrives.
- ~~**Formats stay compatible**, "because they work": layout v18 and the
  store encodings, byte for byte.~~ Superseded 2026-11-04 night (below:
  one layout, v18 migrated in place). Small values must be handled well.
- **Every write carries a durability level** (superseded 2026-11-15 by the stack's acknowledgement
  standard, above) chosen by the caller
  (2026-11-03, refined 2026-11-04): Ephemeral (in memory, queued, best
  effort), Persisted (on disk on at least one node), Replicated (on disk
  on at least k nodes, k per space, default 2), Durable (on disk on all
  available nodes of the replication set; known-dead nodes are not
  waited on; never undone; evidence names who is pending). Every write
  takes it: objects, head commits, claims, node-local spaces.
- (2026-11-04) Merges get the common ancestor when held; lease records
  keep per-field-group clocks; repair is diff only; legacy checkpoint
  readers are dropped; the GC provider is `ReachabilityProvider`. Full
  text: requirements document, section 8, head.
- (2026-11-04) **Ingest is Macha's**: "Dagda doesn't need ingest, that
  will be handled by macha. Remove all code from dagda that handles
  ingest." Dagda holds no ingest, torrent or import code, in the library
  or its tests; `ContractIncludeDirection.TheLibraryNamesNoIngest`
  keeps the library clear. The general machinery Macha's ingest drives
  stays: the `loader` work class (Dannan's), deferred writes and their
  tickets, the DATA credit arbiter and the device reserve.
- (the maintainer, 2026-11-04 evening, the seven open items) Merge the step
  branches to `develop` first, then repin to Dannan 0.3.0 with the
  stand-ins replaced, then step 6 without waiting on Macha. The control
  store's free-space reserve is configurable with a 256 MiB default. A
  missing retention marker over non-empty claims refuses to open and says
  why. The device reserve is configurable, defaults as they are (one per
  node, 8 slots, 2 for control) until measured. A tombstone stamped by a
  clock ahead counts as fresh; a delta carrying a record with no key is
  refused; both in Dagda now and in Macha at the port.
- (the maintainer, 2026-11-04 evening, step 6) **Key wrap**: a node certificate's
  key is a signing key, so each node derives an X25519 wrap key from its
  custody (`derive_local("dagda/wrap/1")`), publishes the public half as
  a Dagda advert signed with its certificate key, and a domain key is
  sealed to each member under HKDF of the X25519 shared secret with
  AES-GCM, the domain and member bound in the AAD. **Step 6 now builds
  everything that needs no head**; the catalogue is a head space at step
  4. **New domains are layout v19**, a new version with its own readers
  and the domain in the AAD (v18 was to stay; superseded the same night,
  next bullet). **The scope check**: `WriteOptions` carry the principal
  (default this node) and the prefix (default the domain's name); the
  put message carries the principal; every storing replica checks
  through `Identity::verify` before storing and refuses with evidence.
- (the maintainer, 2026-11-04 night) **"We don't need backward compatibility":
  drop v18 entirely.** One layout, v19, for every domain, Macha's
  included: the domain in every AAD, the node-local key over every node's
  own ledgers, the v18 readers out of the store (they live only in the
  migration tool) and their known-answer tests with them (the maintainer's
  instruction, not a regression: the count is recorded). **There MUST be
  a working migration tool that does not need 2x the storage**: Macha's
  disks are migrated in place, resumable after a crash, and the Macha
  session's real v18 state directory is its gate. The CONTROL offer check
  under the node principal stays. A member probes its key at activate
  before trusting a blind-adopted backend. **The migration is manual
  only** (the maintainer, the same night, on the Macha session's flag that nothing
  on a live node is repaired by hand): a node that finds a v18 disk
  refuses to start and names `dagda-migrate`; nothing migrates unbidden.
  The store encodings (packs,
  the tree forms, the Merkle tree) are free to change where a step has
  reason; Macha's bytes bind nothing any more.
- (the maintainer, 2026-11-04 night) **Claims and space.** Claims stay released by
  the collector against the owner's head (safe across a partition: a
  release covers only writes the head has seen). Added: **an instant
  delete**, safe because a replica releases only the claims the caller's
  observed clock dominates and keeps any other; and **the collector's
  wait settable per domain**. **Maintenance moves into the node now**
  (the collector and the GC and repair loop), not left to each owner.
- **Do not modify `../macha` until told to.**

From `../dannan/TODO/ACTIVE.md`, binding Dagda, not reopened without
asking:

- (2026-11-02, design) Dagda is a separate library and a peer, one hosted
  system among the others; it links Dannan; a node may run Dannan alone.
- (2026-11-02, design) Head stays in the core: Dagda knows what divergence
  is and calls the owner's merge; it never merges itself.
- (2026-11-03, the maintainer) The store is Dagda: target `dagda`, namespace `dagda`.
- (2026-11-03, the maintainer) Head spaces carry a replica policy from the start:
  `replicas: N` at `open()`.
- (2026-11-03, the maintainer) Scope is looked up in the Lugh head at write time.
- (2026-11-03 night) Ordered execution is a property of a type's
  registration (`Registration.ordered`).
- (2026-11-03 night) Store figures travel as Dannan adverts (wire v1).
- (2026-11-03 night, the maintainer) Dagda is its own project, with its own agent.
