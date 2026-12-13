# The future stamp: the refusal and the rewrite tool (0.8.6 items 2 and 3)

The maintainer's ruling, 2026-12-13, relayed by the coordinator: refuse, with a way out. These
designs go to the coordinator before any code. The tests come from the harms, and each is seen
red before its mend.

## The harm

A register space whose stored head carries a stamp far ahead of real time stays ahead after the
clock is corrected. `next_stamp` takes max(hlc.now, parent.lamport + 1)
(heads/register_map.cpp:398-401), so every later commit in that space is stamped above the
stored stamp. Every peer refuses such a head as ahead (`admit_head`, register_map.cpp:405-411,
against Dannan's `max_ahead`, 5 s, node.h:309). A register commit is answered from its writer
alone (heads/space.cpp:452-470), so the writer acknowledges a write that no peer will take.

Dannan 0.15.0's `now()` refuses only when the clock's own last stamp is ahead
(dannan/contract/hlc.h:101-103). A stored head's stamp never passes through the clock, so this
check has to be Dagda's.

How a clock gets ahead, most likely first: a bad time source, a date set by hand, or a restored
image whose saved time is later than now. A clock that is behind leaves no future stamp
(docs/guide/time.md).

## Item 2: the refusal

**Rule.** In an HLC register space, a commit whose parent's highest stamp has a physical part
more than `max_ahead` past this node's wall time is refused, and nothing is written. The bound
is the clock's `max_ahead()`, the same one peers use to admit a head, so a commit is refused here
exactly when every peer would refuse it. Lamport spaces have no wall time and are not checked.
Reads are not affected.

**Where.** `RegisterMutation::stamp` (register_map.cpp:594), before `next_stamp`:
`HlcStamp{_parent.lamport}.unix_ms()` against the `WallClock` the map already holds
(register_map.h:260). The check runs once per attempt. A conflict retry re-reads the parent and
checks again.

**Error.** A new typed exception in register_map.h, `RegisterStampAhead`, with `space()` (the
space's name) and `ahead()` (milliseconds past the wall). `what()` names both and the way out:
"register space <name>: its highest stamp is <d> ms ahead of this node's clock (bound <b> ms);
commits are refused until the clock passes it or dagda-restamp rewrites the space". It is a
separate final class, not a `RegisterRefused`. Callers that catch `RegisterRefused` today treat
it as a form mismatch, which this is not.

**Log.** One error line per space when the refusal begins, carrying the same text, and one info
line when it ends: the wall has caught up, or a rewritten head has arrived. The line is not
repeated per commit, which keeps a host retrying in a loop from flooding the log. The map tracks
the transition with one atomic per space.

**Status.** `dagda.heads.<space>.stamp_ahead_ms`: how far the current head's highest stamp is past
the wall, 0 when it is not. Also a counter, `dagda.heads.<space>.stamp_ahead_refusals`. The map
updates the distance on every head it is told of (`SpaceSpec::on_head`). The node publishes it in
`publish_status` (node.cpp:1478-1519) through a new `SpaceSpec::status` function that returns the
owner's key and value pairs. That keeps the node from naming the register map.

**At open.** When a register space opens with its head already ahead, the error line is written
then, not at the first commit. An operator sees it on start.

**What it does not do.** It does not move the stored stamps, and it does not refuse a peer's head
(`admit` already does that). It does not wait for the wall to catch up: an ahead of a few seconds
clears by itself as time passes, and a longer one needs the tool.

## Item 3: the rewrite tool, `dagda-restamp`

In `dagda-tools`, beside `dagda-migrate`, with the same key handling and store opening.

**Why every holder, and in step.** A rewrite on one node alone fails. A peer that still holds the
ahead head merges the rewritten one with its own, the merge keeps the higher stamp per register,
and the space goes back ahead on that peer. The node that was rewritten then refuses that peer's
head as ahead, and the two never converge. So every node holding the space runs the tool, and
the tool's output is a function of its inputs alone: the same head and the same arguments give
byte-identical commits on every node.

**Use.**
1. Stop every node holding the space.
2. On each one, `dagda-restamp --store <dir> --space <name> --print` prints, on one line, the
   head's id, the generation the restamp will write, its highest stamp beside the wall clock, and
   the number of registers ahead. The operator checks
   that the head ids match. If they differ, the nodes had not converged, and the tool refuses to
   rewrite (see below).
3. On each one, `dagda-restamp --store <dir> --space <name> --head <id> --at <unix ms>`, with the
   same head and the same `--at` everywhere.
4. Start the nodes.

This order goes into the guide as its own section (`docs/guide/time.md`, "Rewriting a space
stamped ahead"), with the reason each step is there (point 3).

**A rewritten node beside an unrewritten holder** (point 3). If one holder is started before it
was rewritten, the two sides refuse each other, and each says why:
- The rewritten node refuses the old head through `admit`, because it is ahead. The reason names
  the restamp: "peer <id> holds space <name> at a head stamped <d> ms ahead, rewritten here by
  restamp of <head>; stop it and run dagda-restamp there with --head <head> --at <at>".
- The unrewritten node refuses the restamp commit when it is offered. Merging it with its own head
  would keep the higher stamp per register and put the space back ahead. Acceptance checks for a
  restamp whose rewritten head is this node's own tip, or an ancestor of it, and refuses it with
  the same instruction. That node's own commits are already refused by item 2.

Neither side merges, so the space is not taken back ahead. Both log once, and both carry the
reason in the status key `dagda.heads.<space>.stamp_ahead_peer`.

**Rewrite.** One new commit on the head: generation + 1, the old head as its only parent, and a
fixed author for the tool, so it is deterministic. The commit records that it is a restamp: the
head it rewrote, and `--at`. Every register stamped at or below `--at` keeps its stamp. Every
register stamped above `--at` is restamped. Their distinct stamps, in ascending order, map to
consecutive stamps starting just above the highest kept stamp in `--at`'s millisecond (logical
part 0 when none is kept there).

**The remap's room** (the coordinator's point 1). A millisecond holds 65536 logical values, the low
16 bits (dannan/contract/hlc.h:42-46). When the registers ahead need more than the room left in
`--at`'s millisecond, they spill into the following milliseconds, as long as the last mapped stamp
stays at or below this machine's wall when the tool runs. Otherwise the tool refuses, saying how
many distinct stamps need room and how many fit. The operator then picks an earlier `--at`, or
waits.

**The tool's own stamp** (point 2). The restamp commit's lamport is the highest mapped stamp, or
`--at` when nothing was ahead. Either way it is at or below the wall when the tool runs, and the
tool refuses otherwise. The map is monotone, so register order is kept, and so is the order
between kept and restamped registers. The node id in each register is kept, so ties break as
before. The head's lamport becomes the highest new stamp. Values, refs, expiry and tombstones are
untouched.

**Refusals.**
- While the store's lock is held (a running daemon). The tool takes the same exclusive lock the
  node takes at open, and refuses if it cannot.
- When `--head` is not the stored head.
- When `--at` is ahead of this machine's wall clock (that would only move the problem), or when
  the restamped stamps would not fit below the wall plus `max_ahead`.
- When the space is not an HLC register space.

Each refusal exits non-zero, says why, and writes nothing.

**Open questions for the coordinator:**
1. **Settled (the maintainer, 2026-12-13, through Dannan): Dannan adds no call to lower the clock
   ceiling, in 0.16.0 or later.** Neither a new incarnation in the stamp's tiebreak nor a refusal
   until hosted systems report. A node whose persisted ceiling is ahead of the wall has two ways out
   (the coordinator, 2026-12-13): wait for real time to pass the ceiling (HybridClock starts past
   it, dannan/contract/hlc.h:197-199), or rejoin under a new identity, as a fresh node that takes
   the space from its peers. Its stamps then carry a different node id and cannot collide.
   - **Reading the ceiling.** Dannan has an interface: `identity::read_clock_ceiling` for a node
     without key custody (dannan/identity/clock_ceiling.h:33), and `dannan-custody ceiling`, which
     reads either kind and prints the ceiling, the wall and the distance as JSON
     (tools/dannan_custody.cpp:103-134). A sealed ceiling needs the node's credential.
     `dagda-restamp --print` reads the plain file through Dannan's call. Where the ceiling is
     sealed, it says so and names `dannan-custody ceiling`; it never takes a credential itself.
   - **The report.** After a restamp, the tool prints this node's ceiling beside the wall. If it is
     more than `max_ahead` ahead, it says that this node's commits stay refused until it waits
     until <time> or rejoins under a new identity, and it does not say the space is clear. Each
     holder runs the tool, so each holder's report covers that holder. The guide's section has the
     two ways out and the `dannan-custody ceiling` line in its checklist.
2. Do the lease space's records carry HLC stamps in the same way? **Answered by reading (with
   item 2's code): no.** Nothing under dagda/lease names the HLC; a lease's expiry is wall
   milliseconds judged through LeaseKeeper's WallClock (lease/keeper.cpp:45), so the refusal does
   not apply there. A clock set ahead harms a lease differently (its expiry is judged early or late
   by that node), which the two-second bound already limits.

## Tests, from the harms (the coordinator's four first)

1. A stored head a year ahead, a right clock, one commit, two peers. Refused with
   `RegisterStampAhead`, which names the space and the distance. Nothing acknowledged, and the
   peer's head unchanged. (Red today: the commit is acknowledged, and the peer refuses it.)
2. The tool run on both stores, then the same commit is accepted by both peers.
3. Register order is kept across the rewrite: three registers ahead at distinct stamps and two at
   or below `--at`. The pairwise order of all five is the same before and after.
4. The tool is refused against a running daemon (the store's lock held), and nothing is written.

Also:

5. The same head and `--at` on two copies give byte-identical heads.
6. A head a few seconds ahead clears without the tool when the stepped wall passes it, with one
   error line and one info line (no repeat per commit), and the status key back to 0.
7. A mismatched `--head`, and an `--at` ahead of the wall: each refused, nothing written.
8. A Lamport space is never refused, whatever its stamps.
9. The remap's room: registers ahead that spill past `--at`'s millisecond and stay at or below the
   wall are mapped in order; registers ahead that would pass the wall are refused with the count,
   and nothing is written. Also a kept stamp in `--at`'s millisecond with the mapped stamps placed
   above it.
10. The restamp commit's stamp is at or below the wall, and `--print`'s line names the generation,
    the same on two copies.
11. A rewritten node started beside an unrewritten holder: each refuses the other with the reason,
    neither head goes back ahead, and the rewritten node's head is unchanged.
12. A restamp on a node whose ceiling is ahead: the report names the ceiling and the two ways
    out, and does not claim the space is clear; on a node with a sealed ceiling it names
    `dannan-custody ceiling`.
