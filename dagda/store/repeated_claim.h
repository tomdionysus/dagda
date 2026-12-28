//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/contract/horizon.h"
#include "dagda/contract/object_ledger.h"
#include "dagda/export.h"
#include "dagda/store/local_store.h"
#include "dagda/store/messages.h"
#include "dagda/store/storage_pool.h"
#include "dannan/status/log.h"

// A claim made again at a member that may have missed it, or may have had it and let it go. Which of the
// two it was decides whether it is written: one written again after its object stopped being named would
// keep the object until the next sweep, or bring back one a delete had taken. The member judges it by what
// it knows itself: the deletes it has recorded, its heads, and its last complete listing of what they name.
namespace dagda::ledger {
class DeleteRecords;
}

namespace dagda::store {

/// Reads how far a space's usable heads here have come: nothing for a space not open here. Throws when they
/// cannot be read now. Thread-safe; may wait on the space's locks and the state device, so it is called
/// with no claim stripe held.
using ReadSpaceHeads = std::function<std::optional<contract::SpaceHeads>(const contract::SpaceId&)>;

/// What is to be done with a claim made again.
enum class ClaimJudgement : uint8_t {
  /// It may still be needed: make it.
  write = 1,
  /// A delete here had seen it, or the commit that made it is past and nothing here names the object: make
  /// nothing.
  over = 2,
  /// It cannot be told now: make nothing, and let it be asked again.
  unchecked = 3,
  /// The commit that made it is past and its space has not been listed since this node started: make it on a copy
  /// that is here, which the next listing ends if it is over, and bring no copy, since a sweep before the start
  /// may have taken one.
  held = 4,
};

/// One claim made again, with what was read of its space before any claim stripe was taken.
class DAGDA_EXPORT RepeatedClaimCheck {
 public:
  /// `before` is `ledger`'s last listing, taken before `heads` read anything it answers: one taken for a whole
  /// message, whose claims may share what was read. `named` is the space the claim names, or nothing when its
  /// sender could not tell: then the one space `before` gives the author as its own, if there is one. Reads
  /// that space's heads. Throws nothing that `heads` throws: a claim whose heads cannot be read is unchecked.
  /// With no `ledger` only `deletes` can call a claim over; with no `deletes` no delete does. Both must
  /// outlive this.
  RepeatedClaimCheck(const contract::ObjectLedger* ledger, const ledger::DeleteRecords* deletes, contract::ObjectLedger::ReleaseHandle before,
                     const ReadSpaceHeads& heads, const std::optional<contract::SpaceId>& named, const contract::RetentionDot& dot);

  /// What to do with the claim on `id`. Called under the object's claim stripe, which no sweep or delete
  /// of it passes meanwhile. Asks the deletes recorded first, for DATA, which may wait on the state device: a
  /// delete is known here whatever the heads say, and records that cannot be read leave the claim unchecked.
  /// Then reads the ledger's published horizons, never a head.
  ClaimJudgement judge(contract::RetentionClass object_class, const contract::ObjectId& id) const;

 private:
  const contract::ObjectLedger* const _ledger;
  const ledger::DeleteRecords* const _deletes;
  const contract::RetentionDot _dot;
  const bool _named;
  const contract::ObjectLedger::ReleaseHandle _before;
  const std::optional<contract::SpaceId> _space;
  std::optional<contract::SpaceHeads> _heads;
  bool _unread = false;
};

/// What a node makes repeated claims on, and what it judges them by. All outlive their user.
struct DAGDA_EXPORT RepeatReplica {
  StoragePool& data;                               ///< This node's DATA pool.
  LocalStore& control;                             ///< Its CONTROL store.
  contract::ClaimStore& claims;                    ///< Its claims.
  const contract::ObjectLedger* ledger = nullptr;  ///< Its published listings; none, and only a recorded delete ends a claim.
  const ledger::DeleteRecords* deletes = nullptr;  ///< What its deletes named; none for no record.
};

/// One message of claims made again on this node, whoever asks: a peer, or this node of itself.
class DAGDA_EXPORT RepeatHere {
 public:
  /// How it ended.
  enum class End : uint8_t {
    done,     ///< Every claim was answered.
    late,     ///< The sender's time ran out part way: what was made stands.
    no_room,  ///< The bytes could not be stored: what was made stands.
  };
  /// What was made.
  struct Outcome {
    /// An answer for each id of each claim, in the request's order. Whole only when done.
    std::vector<message::Repeated> answers;
    End end = End::done;  ///< How it ended.
    bool stored = false;  ///< The bytes were put here, where the object was not.
  };
  /// Reads the heads of each claim's space once, through `heads`, so it is made before any admission or claim
  /// stripe is taken. `request` and what `replica` names outlive this.
  RepeatHere(const RepeatReplica& replica, const ReadSpaceHeads& heads, const message::RepeatRequest& request, const dannan::status::ScopedLogger& logger);
  /// Judges each claim and makes the ones to be made, a batch of objects at a time under their claim stripes:
  /// the bytes first where the object is missing, then its claims. `late` is asked before each batch. Waits on
  /// the state device, and on the device of the object's class; the caller holds the device's admission.
  Outcome make(const std::function<bool()>& late) const;

 private:
  const RepeatReplica _replica;
  const message::RepeatRequest& _request;
  const dannan::status::ScopedLogger& _logger;
  std::vector<RepeatedClaimCheck> _checks;
};

}  // namespace dagda::store
