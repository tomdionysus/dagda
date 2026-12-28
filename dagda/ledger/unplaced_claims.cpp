//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/unplaced_claims.h"

#include <algorithm>
#include <utility>

namespace dagda::ledger {

using contract::RetentionClass;

UnplacedClaims::UnplacedClaims(const contract::ClaimStore& claims, const store::StoragePool& data, const store::LocalStore& control)
    : _claims(claims), _data(data), _control(control) {}

bool UnplacedClaims::unplaced(RetentionClass type, const contract::ObjectId& id) const {
  if (_listing->referenced(type, id)) return false;
  const auto& clock = _listing->clock();
  const auto claims = _claims.claims(type, id);
  return std::any_of(claims.adds.begin(), claims.adds.end(), [&](const auto& claim) {
    const auto& [author, sequence] = claim;
    const auto seen = clock.find(author);
    return (seen == clock.end() || seen->second < sequence) && !_placed.contains(author);
  });
}

void UnplacedClaims::look(const ListingHandle& listing, size_t limit, uint64_t now_unix_ms, std::chrono::milliseconds grace) {
  if (!listing) return;
  if (listing != _listing) {
    _listing = listing;
    _placed.clear();
    std::set<contract::NodeId> shared;
    for (const auto& [space, coverage] : listing->spaces())
      for (const auto& author : coverage.own)
        if (!_placed.insert(author).second) shared.insert(author);
    for (const auto& author : shared) _placed.erase(author);
  }
  for (size_t looked = 0; looked < limit; ++looked) {
    bool complete = false;
    const auto id = _claims.next_retained(_at, _cursor, complete);
    if (!id) {
      if (!complete) return;
      _cursor.reset();
      if (std::exchange(_at, _at == RetentionClass::data ? RetentionClass::control : RetentionClass::data) == RetentionClass::data) continue;
      const auto found = std::exchange(_walk, {});
      const dannan::contract::Lock lock(_mutex);
      _figures = found;
      return;
    }
    if (!unplaced(_at, *id)) continue;
    // No age: no copy is here, or it cannot be read.
    const auto untouched = _at == RetentionClass::data ? _data.untouched_for(*id) : _control.untouched_for(*id);
    if (!untouched || *untouched <= grace) continue;
    ++_walk.objects;
    _walk.bytes += _at == RetentionClass::data ? _data.payload_size(*id) : _control.payload_size(*id);
    const auto age = static_cast<uint64_t>(untouched->count());
    const auto written = now_unix_ms > age ? now_unix_ms - age : 1;
    if (!_walk.oldest_unix_ms || written < _walk.oldest_unix_ms) _walk.oldest_unix_ms = written;
  }
}

UnplacedClaims::Figures UnplacedClaims::figures() const {
  const dannan::contract::Lock lock(_mutex);
  return _figures;
}

}  // namespace dagda::ledger
