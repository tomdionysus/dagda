# Caught up {#caught_up}

A node holding a head space can be behind its peers: it has just started, it was cut off, or a
peer committed a moment ago and the commit has not arrived yet. Most reads do not mind. Some do:
a sign-in that must not accept a revoked session, a uniqueness check before allocating a number,
a fetch that must see the push a client made through another node. The caught-up signal says,
per space, whether this node holds everything its peers hold.

## What caught up means

A node is caught up in a space when its committed head covers the heads of its peers that hold
the space. A peer's head is covered when it is the committed head, an ancestor of it, or a head
held here whose clock the committed head's clock covers: every mutation it holds is in the
committed head too.

Which peers count. From 0.8.6 the holders are the cluster's agreed members, less this node and
those that answer that the space is not open there. A member that is not active (cut off, or past
Dannan's `dead_after`) is still a holder, and is counted as unheard. Before 0.8.6 only the active
members counted, so a node cut off from every holder compared none and answered caught up.

- **A majority space** (`SpaceSpec::majority`) is caught up when this node and the holders it
  covers are more than half of the holders, this node counted. A holder cut off by a split counts
  against, so the majority side answers as soon as its peers do, and a minority side answers
  false.
- **Any other space** is caught up when every active holder has answered, more than half of the
  holders have, this node counted, and none of them is ahead. A holder that does not answer holds the answer back
  until it answers or leaves the active set.
- **No holder at all** (no other agreed member holds the space): caught up, with `peers_compared`
  zero. There is no separate "alone" value: a host acts on `caught_up` only, and the count is there
  for Status and audit.

A peer head this node does not cover is fetched. With maintenance on, the convergence loop's next
run does it. With maintenance off, from 0.8.6, one catch-up read at a time runs for it, bounded by
`survey_call` and tried again on a doubling backoff while it fails; before 0.8.6 nothing fetched it,
and the node stayed behind however often it asked.

A node-local space has no peers and is always caught up.

## The answer

`dagda::CaughtUp` is evidence, not a boolean:

- `caught_up`, what a host acts on;
- `peers_compared`, how many holders were compared;
- `behind`, each peer head this node does not cover, by peer;
- `unheard`, the holders that did not answer;
- `at`, the committed head compared.

A true answer or notice moves the space's current view to `at` before it is posted, so a read
with no head named (`lookup`, `list` and the rest at none) right after it sees everything the
answer covered. A read at `at` sees the same head; the view may have moved past it since.

## Watching

`Context::Heads::watch_caught_up` posts where the space stands once its holders have been asked,
then each time `caught_up` changes, in either direction. Readiness follows it: an endpoint that
must not serve a lagging view goes unready when the space falls behind and ready again when it
catches up.

A notice is not repeated. While the space stays caught up, nothing more is posted, however
many commits arrive. So work begun on a notice that cannot finish (a read that runs out of time)
must not wait for the next notice, which may never come. Retry it from `caught_up`'s answer
instead: ask with `Freshness::fresh` and a deadline, and try again when it answers.

@snippet caught_up.cpp watch

`unwatch_caught_up` fences delivery: once it returns nothing more is delivered for the token, and a
notice already posted and not yet run is dropped. It waits for that watch's notice running on
another thread, never for one it is called from, so a notice may unwatch itself. Never call
`unwatch_caught_up` while holding a lock the watch's notice takes.

## Asking

`Context::Heads::caught_up` answers once, by a deadline, in one of two ways.

- **`Freshness::table`** answers from what the peers last reported. Only a peer marked stale since
  is asked again, so while a watch stands and nothing has moved it answers at once with no
  network at all. It can miss a commit a peer made a moment ago, whose notice is still on its way.
- **`Freshness::fresh`** asks every holder at the call. It promises read after write across nodes:
  any head a majority of the holders accepted before the call is covered here, or the answer is
  false at the deadline. It waits, by its deadline, for this node to catch up. It costs one round
  trip to the holders, as the write's own acknowledgement does. Use it at the start of an
  operation that must see another node's write: a fetch after a push, an allocation after another
  node's.

@snippet caught_up.cpp fresh

## What it costs

The signal is built from traffic that already flows, and nothing runs for a space nobody watches
or asks about.

- A table of the heads each holder last reported is kept only while a watch stands or a query is
  waiting. It is compared with the committed head locally, so this node's own head moving costs no
  network.
- A peer is asked again only when an event says it moved: its notice, its generation advert
  changing (which catches a dropped notice), or its joining. That is one asynchronous call to that
  one peer, never to every peer. At most one is in flight per peer, notices arriving meanwhile
  cause one more, and a peer is asked at most once per `ExchangeOptions::caught_up_min_interval`
  (100 ms) on its notices.
- No thread blocks and nothing polls. The only timer that runs without an event is the retry of a
  holder that did not answer, on a doubling backoff from one second to thirty.
