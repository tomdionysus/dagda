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

#include "dagda/contract/claim_store.h"
#include "dagda/contract/horizon.h"
#include "dagda/contract/object_ledger.h"
#include "dagda/export.h"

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

}  // namespace dagda::store
