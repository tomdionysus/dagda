//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/contract/in_flight.h"
#include "dagda/export.h"
#include "dagda/store/local_store.h"
#include "dagda/store/messages.h"
#include "dagda/store/object_id.h"
#include "dagda/store/object_lock.h"
#include "dannan/context.h"
#include "dannan/identity/node_id.h"
#include "dannan/sched/work.h"

namespace dagda::store {

/// What making a CONTROL object local came to (contract version 9): `held`, it is in this
/// node's control store on return; `asked`, the present peers asked, sorted; `given_up`,
/// those asked that had neither sent a copy nor answered by the deadline, sorted, empty when
/// it is held; `lacking`, those that answered that they do not hold it, sorted, empty when it is
/// held; `why`, the last failure when it is not; `bytes`, what a peer sent of an object that
/// checks, kept or not. A peer asked and in neither list answered
/// something else: it refused, or sent a copy that does not check.
struct DAGDA_EXPORT ControlLocal {
  bool held = false;                               ///< In this node's control store on return.
  std::vector<dannan::identity::NodeId> asked;     ///< Present peers asked, sorted.
  std::vector<dannan::identity::NodeId> given_up;  ///< Asked, and silent by the deadline, sorted.
  std::vector<dannan::identity::NodeId> lacking;   ///< Answered that they do not hold it, sorted.
  std::string why;                                 ///< The last failure, when not held.
  uint64_t bytes = 0;                              ///< Bytes of the object a peer sent, kept or not.
};

/// Brings a CONTROL object this node lacks into its control store.
class DAGDA_EXPORT ControlObjectSource {
 public:
  virtual ~ControlObjectSource() = default;
  /// True when the object is local on return.
  virtual bool ensure_control_local(const ObjectId& id) = 0;
};

/// Pulls CONTROL objects from peers (requirement S29; Macha's
/// cluster/control_objects.*). They are head data, not DATA replicas: every
/// active peer is asked over CONTROL at speculative priority, so the search
/// never holds up health or a commit's own traffic and needs no DATA session,
/// and it takes no DATA credit (the control store is not on the DATA device).
/// What a peer sends is checked against the id before it is kept. It comes with the
/// sender's CONTROL claims, which are made this node's before the bytes are stored: a
/// node frees only what was claimed there and released, so a copy kept with no claim
/// would stay for good. A copy whose claims cannot be recorded is not kept.
///
/// Thread-safe. pull() waits on the peers, each for at most `per_peer` and less
/// when the call moves nothing for `watch`; never from one of the io context's
/// threads.
class DAGDA_EXPORT ControlObjectFetch final : public ControlObjectSource {
 public:
  /// Told the bytes and duration of each object received.
  using Observer = std::function<void(uint64_t bytes, std::chrono::steady_clock::duration)>;

  /// Keeps what it pulls in `control` and its claims in `claims`, under `locks`, the node's claim
  /// stripes. All must outlive this.
  ControlObjectFetch(dannan::Context& context, LocalStore& control, contract::ClaimStore& claims, ClaimLocks& locks,
                     std::chrono::milliseconds per_peer = std::chrono::seconds(30), dannan::net::CallWatch watch = {});

  /// pull() with no observer.
  bool ensure_control_local(const ObjectId& id) override { return pull(id, {}); }
  /// Asks the active peers in turn until one sends a copy that checks, telling `observe` of it.
  /// True when the object is local on return.
  bool pull(const ObjectId& id, const Observer& observe);
  /// pull() with a bound on the whole of it, for repair: the peers asked in turn, so that one copy
  /// crosses the link and not one from every holder, and each given its part of the time left, so
  /// that a silent one leaves time for those after it. A miss is the caller's to report: it is
  /// logged here at debug alone.
  ControlLocal pull_in_turn(const ObjectId& id, std::chrono::milliseconds bound, const Observer& observe);
  /// The same object, asked of every active peer at once at `frame`, each given `bound`: the first
  /// copy that checks is kept and the other calls cancelled. Waits `bound` at most, whatever the
  /// peers do, so a message handler may call it: no bounded work hides an unbounded wait
  /// (docs/principles-and-laws.md, the end-to-end invariant).
  bool pull_within(const ObjectId& id, std::chrono::milliseconds bound, dannan::sched::FrameType frame, const Observer& observe) {
    return fetch_within(id, bound, frame, observe).held;
  }
  /// pull_within(), saying which peers it asked and which it gave up on (ControlLocal).
  ControlLocal fetch_within(const ObjectId& id, std::chrono::milliseconds bound, dannan::sched::FrameType frame, const Observer& observe);
  /// The owner begins to stop: a pull in flight, of either form, ends at once, and neither asks a
  /// peer after, so a peer that does not answer never holds the stop (law 4). Idempotent;
  /// thread-safe; waits on nothing.
  void begin_stop() noexcept {
    _stop.request_stop();
    _calls.stop();
  }

 private:
  /// Asks the peers in turn, all of them within `bound`; none: each for `_per_peer`.
  ControlLocal ask_in_turn(const ObjectId& id, std::optional<std::chrono::milliseconds> bound, const Observer& observe);
  /// Records the claims, then stores the bytes. Why it could not, or empty when the copy is held.
  std::string keep(const message::ControlObject& object);

  dannan::Context& _context;
  LocalStore& _control;
  contract::ClaimStore& _claims;
  ClaimLocks& _claim_locks;
  const std::chrono::milliseconds _per_peer;
  const dannan::net::CallWatch _watch;
  const dannan::status::ScopedLogger _logger;
  /// Ends fetch_within()'s wait.
  std::stop_source _stop;
  /// The calls pull() waits on, which the stop ends.
  contract::InFlightCalls _calls{"the store is stopping; the control object's call was cancelled"};
};

}  // namespace dagda::store
