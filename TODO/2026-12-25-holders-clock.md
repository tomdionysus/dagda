# The holders' clock counts every member that may hold the space

LDC's rulings of 2026-12-24, about 22:45Z (ACTIVE.md, Decisions), as they are to be built on `feature/holders-clock`. For 0.9.0, red first.
The two findings are in COMPLETED.md, "The holders' clock: two findings".

## Mend 1: a member that is starting

- `Spaces` reads at construction which spaces have a directory in its state (`space_directory`), once. `Spaces::handle`'s `not_open` answers
  `space_not_open` for a space with none, and a new code, `space_held_not_open` (503), for one it holds and has not opened.
- `CaughtUpTracker::answered` needs no change for it: any refusal but `space_not_open` reads as unheard, is asked again, and `held_by_all()`
  is not known until the member is heard.
- `Exchange::note_refusal` takes both codes as "without the space" for a repair round. Otherwise a member that holds a space it never opens
  would fail every round for ever, which holds back every garbage collection on the peers, not only this space's sweep (the fault
  `feature/space-members` mended).
- Consequence for caught-up, to be said in docs/guide/caught-up.md: a member that holds the space and has not opened it is in `unheard`.

## Mend 2: a member with no head spaces at all

- `dagda/forms` gains a second flag, `forms_no_heads`: heads are off and the state has no head-space directory. Set at node.cpp:248.
- For the sweep alone (`held_by_all()` and `holding()`), a member's record is weighed with its answer:
  1. never heard (no incarnation): unheard;
  2. no advert beginning `dagda` and the answer "unrecognised": holds nothing;
  3. `forms_no_heads`: holds nothing;
  4. a Dagda advert without `forms_keep_both`: unheard whatever it answers, and `sweep_holding` names it.
- Caught-up keeps its own rule for rule 4 (a 0.8.x member that answers `space_not_open` still holds no such space back), so the sweep's
  verdict is kept apart from `Peer::holds`.
- A stopping member answers "unrecognised" too, but its record still shows its Dagda adverts, so it stays unheard.

## How the tracker is built

- `CaughtUpTracker::Services` gains an optional `unhandled(reply)`, "this node has no handler for it" (the refusal `unrecognised`), empty by
  default; the exchange fills it beside `not_open`. `Peer` keeps the answer as it keeps `holds`: while the peer is away, and until it is
  active again or answers otherwise.
- One verdict for each peer serves `held_by_all()` and `holding()` alone, in this order: no incarnation is unheard; `forms_no_heads` holds
  nothing; a Dagda advert without `forms_keep_both` is unheard; `unhandled` is unheard if the record shows Dagda, and otherwise holds
  nothing; not holding the space holds nothing; otherwise heard if its heads are known, else unheard.
- `unheard_since` follows that verdict (only `holding()` reads it), weighed after each change to a peer's record, heads or answer. The
  caught-up reports do not change.
- "Shows Dagda" and "reads keep-both" are one helper, shared with `members_not_reading_keep_both` (register_map.cpp).

## Left as it is

A member that truthfully answered "never held", then opens the space, takes a head and goes away before its advert is heard, is still left
out while away. Counting every absent member would make caught-up wait on absent nodes that never held the space. The merge drops what it
brings back wherever the register has a dot; the case after a reform is covered by the second test below.

## Tests, each red first

1. A starting member that holds the space is asked before it opens it, then goes away: the holders' clock is not known meanwhile.
2. A member running Dannan alone, and one with heads off and no state, do not hold the sweep; one with heads off over a state that has the
   space does, and is named.
3. A record with Dagda and without the keep-both flag holds the sweep whatever it answers.
4. The returning old copy: a put its remover never saw comes back alone (a pin; registers.md says it is add-wins), and old-form registers
   after a reform whose marks went early (red, then expected green under both mends; **if it stays red, tell LDC before a third mend**).
