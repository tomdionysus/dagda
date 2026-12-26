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
#include <set>
#include <span>
#include <string>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/contract/in_flight.h"
#include "dagda/contract/object_ledger.h"
#include "dagda/export.h"
#include "dagda/store/object_id.h"
#include "dagda/store/remove.h"
#include "dannan/context.h"
#include "dannan/contract/time_source.h"
#include "dannan/identity/node_id.h"

// The question asked before a CONTROL object goes sooner than the grace (the maintainer,
// 2026-12-26): does anything in the cluster still keep it? Every member and every node present says
// whether a claim, a reader's hold, a recent put or its own inventory keeps the object there. One
// that does not answer, or that counts a member nobody asked, leaves the object its whole grace:
// silence holds back collection and never a write.
namespace dagda::store {

/// What a node judges the question on: its claims, the inventory it last published and whether that
/// is still the state, what its readers hold, and how long an object put again is left alone.
struct DAGDA_EXPORT UnkeptReplica {
  const contract::ClaimStore& claims;              ///< This node's claims.
  const contract::ObjectLedger& ledger;            ///< Whose published inventory says what the state refers to.
  const InventoryCurrency& currency;               ///< Whether that inventory is still the state.
  std::function<bool(const ObjectId&)> held_here;  ///< Whether a reader or an operation here holds the object.
  std::chrono::milliseconds put_again_grace{};     ///< How long an object put again is kept from its last put.
  const dannan::contract::WallClock& wall;         ///< The clock the put was recorded on.
};

/// Whether this node's host put the object again within `grace` of `unix_ms`. A put later than
/// `unix_ms`, the clock having gone back, counts as within it.
DAGDA_EXPORT bool put_again_within(const contract::ClaimStore::Claims& claims, std::chrono::milliseconds grace, uint64_t unix_ms) noexcept;

/// This node's answer: for each CONTROL object, in the order asked, whether nothing here keeps it,
/// neither a claim, a hold, a put within the grace nor the inventory. No answer, with `why`, when the
/// node cannot tell: no inventory published, one incomplete or behind the state (asked before the
/// judgement and again after it), or neither an owner nor an open space to publish one. Thread-safe;
/// waits on the state device (the claims' ledger).
DAGDA_EXPORT std::optional<std::vector<bool>> unkept_here(const UnkeptReplica& replica, std::span<const ObjectId> ids, std::string& why);

/// Asks the other members. One caller at a time beside begin_stop(), which any thread may call.
class DAGDA_EXPORT UnkeptSurvey {
 public:
  /// `deadline` bounds each call to a peer. `context` outlives this.
  UnkeptSurvey(dannan::Context& context, std::chrono::milliseconds deadline);
  UnkeptSurvey(const UnkeptSurvey&) = delete;
  UnkeptSurvey& operator=(const UnkeptSurvey&) = delete;

  /// Those of `ids` that every other member and every other node present says it does not keep; this
  /// node's own answer is the caller's to have taken. Empty, with nobody asked, while a member is not
  /// present; empty when one does not answer, when one counts a member that was not asked, or when a
  /// member or a node came meanwhile. A node alone gets all of them back. Peers are asked one after another, so one that is
  /// silent costs a single deadline. Waits on the network; never from an io context's thread.
  std::vector<ObjectId> unkept(const std::vector<ObjectId>& ids);
  /// Ends the call in flight at once and refuses the rest: unkept() answers none from now on.
  void begin_stop() { _calls.stop(); }

 private:
  // False when `peer` does not answer or counts a member outside `asked`; otherwise `ids` keeps what
  // it does not keep.
  bool ask(const dannan::membership::NodeRecord& peer, const std::set<dannan::identity::NodeId>& asked, std::vector<ObjectId>& ids);
  // Every member and every node present, this node excepted.
  std::set<dannan::identity::NodeId> others() const;

  dannan::Context& _context;
  const std::chrono::milliseconds _deadline;
  const dannan::status::ScopedLogger _logger;
  contract::InFlightCalls _calls{"the node is stopping"};
};

}  // namespace dagda::store
