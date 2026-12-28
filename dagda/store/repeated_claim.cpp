//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/repeated_claim.h"

#include <algorithm>
#include <exception>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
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
  // Not listed since this node started: a listing before that may have come to the number, and a sweep followed.
  if (!coverage) return ClaimJudgement::held;
  // Heads are kept over a start, so no listing here has ever come to the number and none has ended the claim: the
  // one that comes to it ends it, if it is over, as it does one the commit made.
  if (!listed) return ClaimJudgement::write;
  if (listing->referenced(object_class, id)) return ClaimJudgement::write;
  const auto inventory = _ledger->inventory();
  if (inventory && inventory->referenced(object_class, id)) return ClaimJudgement::write;
  return ClaimJudgement::over;
}

RepeatHere::RepeatHere(const RepeatReplica& replica, const ReadSpaceHeads& heads, const message::RepeatRequest& request,
                       const dannan::status::ScopedLogger& logger)
    : _replica(replica), _request(request), _logger(logger) {
  const auto listing = _replica.ledger ? _replica.ledger->release() : nullptr;
  struct Read {
    std::optional<contract::SpaceHeads> heads;
    bool failed = false;
  };
  std::map<SpaceId, Read> read;
  const ReadSpaceHeads once = [&](const SpaceId& space) {
    const auto [found, fresh] = read.try_emplace(space);
    auto& kept = found->second;
    if (fresh && heads) {
      try {
        kept.heads = heads(space);
      } catch (const std::exception& error) {
        kept.failed = true;
        _logger.debug("a repeated claim is not judged, the heads of its space cannot be read: " + std::string(error.what()));
      }
    }
    if (kept.failed) throw std::runtime_error("the space's heads cannot be read");
    return kept.heads;
  };
  _checks.reserve(_request.claims.size());
  for (const auto& claim : _request.claims) _checks.emplace_back(_replica.ledger, _replica.deletes, listing, once, claim.space, claim.dot);
}

RepeatHere::Outcome RepeatHere::make(const std::function<bool()>& late) const {
  using message::Repeated;
  const bool is_data = _request.object_class == contract::RetentionClass::data;
  // Each object's claims, by where their answers go.
  struct Asked {
    size_t claim;
    size_t answer;
    bool may_bring;
  };
  std::map<ObjectId, std::vector<Asked>> by_id;
  size_t count = 0;
  for (size_t i = 0; i < _request.claims.size(); ++i)
    for (const auto& id : _request.claims[i].ids) by_id[id].push_back({i, count++, true});
  std::vector<ObjectId> ids;
  ids.reserve(by_id.size());
  for (const auto& [id, claims] : by_id) ids.push_back(id);

  Outcome out;
  auto& answers = out.answers;
  answers.assign(count, Repeated::unchecked);
  const auto step = [&](std::span<const ObjectId> part) {
    if (late()) {
      out.end = End::late;
      return false;
    }
    std::map<ObjectId, std::vector<Asked>> wanted;
    for (const auto& id : part)
      for (auto one : by_id.at(id)) {
        const auto judged = _checks[one.claim].judge(_request.object_class, id);
        if (judged == ClaimJudgement::over) answers[one.answer] = Repeated::over;
        if (judged != ClaimJudgement::write && judged != ClaimJudgement::held) continue;
        // One a delete has marked is going: not present.
        answers[one.answer] = Repeated::absent;
        one.may_bring = judged == ClaimJudgement::write;
        if (!_replica.data.claim_locks().deleting(id)) wanted[id].push_back(one);
      }
    if (wanted.empty()) return true;
    std::vector<ObjectId> held;
    for (const auto& [id, claims] : wanted) held.push_back(id);
    std::vector<ObjectId> missing;
    try {
      missing = is_data ? _replica.data.renew(held) : _replica.control.renew(held);
    } catch (const std::exception& error) {
      // Neither held nor known to be missing: still owed.
      _logger.warn("claims not made, an object here could not be renewed: " + std::string(error.what()));
      for (const auto& [id, claims] : wanted)
        for (const auto& one : claims) answers[one.answer] = Repeated::unchecked;
      return true;
    }
    for (const auto& id : missing) {
      if (!_request.data) {
        wanted.erase(id);
        continue;
      }
      auto& claims = wanted.at(id);
      std::erase_if(claims, [&](const Asked& one) {
        if (!one.may_bring) answers[one.answer] = Repeated::unchecked;
        return !one.may_bring;
      });
      if (claims.empty()) {
        wanted.erase(id);
        continue;
      }
      // Under the stripe the claim is made under: no delete or sweep comes between them.
      if (is_data ? !_replica.data.put(id, *_request.data, _request.classes.value_or(ledger::PutClasses::written("")))
                  : !_replica.control.put(id, *_request.data)) {
        out.end = End::no_room;
        return false;
      }
      out.stored = true;
    }
    std::map<RetentionDot, std::vector<ObjectId>> by_dot;
    for (const auto& [id, claims] : wanted)
      for (const auto& one : claims) by_dot[_request.claims[one.claim].dot].push_back(id);
    if (!by_dot.empty()) _replica.claims.retain_dots(_request.object_class, by_dot);
    for (const auto& [id, claims] : wanted)
      for (const auto& one : claims) answers[one.answer] = Repeated::stands;
    return true;
  };
  (void)_replica.data.claim_locks().in_batches(ids, step);
  return out;
}

}  // namespace dagda::store
