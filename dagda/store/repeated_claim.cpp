//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/repeated_claim.h"

#include <exception>
#include <utility>

#include "dagda/ledger/delete_records.h"

namespace dagda::store {
namespace {

using contract::ReleaseHorizon;
using contract::RetentionClock;
using contract::RetentionDot;
using contract::SpaceId;

bool covers(const RetentionClock& clock, const RetentionDot& dot) {
  const auto found = clock.find(dot.origin);
  return found != clock.end() && found->second >= dot.sequence;
}

// The one space `listing` gives the author as its own; nothing for none, or for several.
std::optional<SpaceId> owner_of(const ReleaseHorizon* listing, const contract::NodeId& author) {
  std::optional<SpaceId> out;
  if (!listing) return out;
  for (const auto& [space, coverage] : listing->spaces()) {
    if (!coverage.own.contains(author)) continue;
    if (out) return std::nullopt;
    out = space;
  }
  return out;
}

}  // namespace

RepeatedClaimCheck::RepeatedClaimCheck(const contract::ObjectLedger* ledger, const ledger::DeleteRecords* deletes, contract::ObjectLedger::ReleaseHandle before,
                                       const ReadSpaceHeads& heads, const std::optional<SpaceId>& named, const RetentionDot& dot)
    : _ledger(ledger),
      _deletes(deletes),
      _dot(dot),
      _named(named.has_value()),
      _before(std::move(before)),
      _space(named ? named : owner_of(_before.get(), dot.origin)) {
  if (!_ledger || !_space || !heads) return;
  try {
    _heads = heads(*_space);
  } catch (const std::exception&) {
    _unread = true;
  }
}

ClaimJudgement RepeatedClaimCheck::judge(contract::RetentionClass object_class, const contract::ObjectId& id) const {
  if (_deletes && object_class == contract::RetentionClass::data) {
    try {
      if (_deletes->covers(id, _dot)) return ClaimJudgement::over;
    } catch (const std::exception&) {
      return ClaimJudgement::unchecked;
    }
  }
  if (_unread) return ClaimJudgement::unchecked;
  // No space to ask, or one no listing ever covers: a claim held too long costs room, one lost costs the object.
  if (!_heads || !_heads->listed) return ClaimJudgement::write;
  const auto listing = _ledger->release();
  // Another space may have come to give the author as its own since.
  if (!_named && listing != _before && owner_of(listing.get(), _dot.origin) != _space) return ClaimJudgement::write;
  const contract::SpaceCoverage* coverage = nullptr;
  if (listing)
    if (const auto found = listing->spaces().find(*_space); found != listing->spaces().end()) coverage = &found->second;
  if (coverage && !coverage->says) return ClaimJudgement::write;
  const bool listed = coverage && covers(coverage->commits, _dot);
  if (!covers(_heads->commits, _dot)) {
    // The commit has not come here. A newer listing that has it was read after the heads were: it came
    // meanwhile, and a sweep with it perhaps.
    return listed && listing != _before ? ClaimJudgement::unchecked : ClaimJudgement::write;
  }
  if (!listed) return ClaimJudgement::unchecked;
  if (listing->referenced(object_class, id)) return ClaimJudgement::write;
  const auto inventory = _ledger->inventory();
  if (inventory && inventory->referenced(object_class, id)) return ClaimJudgement::write;
  return ClaimJudgement::over;
}

}  // namespace dagda::store
