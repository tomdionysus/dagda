# The bounded converged read (2026-12-13)

Ruled by the coordinator (~14:20Z): lands on develop as its own commit, before the restore
guard's (A) and (B), which build on it. Work tree: `build/wt-guard` (the guard's uncommitted
plumbing, `survey_bound(by)`, is reused; split the commits at the squash: this first).

## The finding

One spaces worker per node (`heads/spaces.cpp:92-104`, one FIFO queue) runs every space's host
jobs and the lease refreshes. `Space::converged()` on a cache miss runs `Exchange::read_base`
(`exchange.cpp:1311`): `discover_or_form` (generation <= 1) or `read_group`: discover (one
survey_call), then `settle_heads` per head not held: `history_holders` (one survey_call) and an
import walk per holder (one survey_call per entry), then reconcile (merge commits, bounded as
commits). No overall bound. Seen: build node E gdb, a's worker in `HeadLeaseRecords::refresh` ->
`converged` -> `discover_accepted_heads` held at c's gated get_heads (survey_call 60 s), the
release and the join queued behind. Pre-existing on develop.

## The mend (accepted)

1. `Exchange::read_base` takes `by = now + survey_call` and carries it: `discover_or_form(.., by)`
   (discover with min(bound, survey_bound(by)), recover's calls survey_bound(by), its inner
   read_group with by), `read_group(.., by)` (discover with survey_bound(by)), `settle_heads(.., by)`
   (already plumbed: holders and imports take survey_bound(by), none started at zero, the rootless
   re-import at :1079 passes by). Founding's publish and reconcile's publish are commits, bounded
   as one (commit_call), stated, not cut. Maintenance's read_group/repair keep no `by` (own thread).
2. Short: a read that left anything because of the time point (a peer whose ask ended at it, a
   head left unasked or unimported) is short. It returns the head it settled (own head or better,
   as read_record's fallback), is NOT cached as current (a stale view never passes as full), counts
   `converged_short` in status, and keeps a why naming each peer and stage
   ("<host> (no answer by the read's time point, survey|history|import)").
3. Single-flight: the worker is serial, so "join the read in flight" is by ticket: a caller takes a
   ticket at submit (the running read's number, or the next one); when its job runs, a finished read
   numbered >= its ticket answers it, if the replica's committed generation has not passed that
   read's head. Callers: Heads read in context.cpp (run_on_spaces), lease refresh (already
   coalesced by `refreshing`), commit_join's reads.
4. Condition 2: claims stay on `read_by_majority(by)` and answer `failed` short. Callers that see a
   short converged read, none writing on it: Heads::read / current (host reads), the lease refresh
   and `HeadLeaseRecords::read`, the release's read (A) (its commit is proposed on its parent and
   refused by peers if stale: the commit decides, not the view), the post-commit fold. To verify
   each in code before the report: production callers of converged() are space.cpp:107, 116, 118,
   136, 164 and head_records.cpp:59, 115, 152.

## Tests (each red without its half)

- Stall: the `HeldLeaseSpace` fixture (heads_survey_test), a's stepped clock still: the release is
  answered with a result, not late; a call on a second space is not held. Rename
  `AReleaseWaitsForNoPeerItCannotRead` (wrong premise: a release does read peers, just not a majority).
- Single-flight: two readers of one space while the read is gated: both get the one result; the
  gated get_heads entered once.
- The guard's (B) claim test then runs on top.

## Input read owed

New longest stall: one survey_call per converged read; N queued reads of different spaces cost N x
survey_call at most (2.5 s default); say whether that is too long for hosts' deadlines.
