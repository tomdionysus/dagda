//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/unreferenced.h"

#include <algorithm>
#include <iterator>
#include <set>
#include <utility>
#include <vector>

namespace dagda::store {

using contract::RetentionClass;

UnreferencedEvidence unreferenced_here(const RemoveReplica& replica, const UnreferencedQuery& query, const std::function<std::optional<std::string>()>& stop) {
  UnreferencedEvidence out;
  out.older_than = std::max(query.older_than.value_or(std::chrono::milliseconds(0)), std::chrono::milliseconds(0));
  const auto limit = std::clamp<size_t>(query.limit, 1, unreferenced_page_limit);

  const auto inventory = replica.ledger ? replica.ledger->inventory() : nullptr;
  if (!inventory || !inventory->complete()) {
    out.why = inventory ? "the node's inventory is incomplete" : "the node has published no inventory yet";
    return out;
  }
  const auto behind = [&] { return replica.currency ? replica.currency->behind(*inventory) : std::nullopt; };
  if (auto why = behind()) {
    out.why = std::move(*why);
    return out;
  }
  const bool owned = !replica.currency || replica.currency->owned();

  std::vector<ObjectId> retired;
  retired.reserve(inventory->garbage().size());
  for (const auto& entry : inventory->garbage()) retired.push_back(entry.id);
  std::sort(retired.begin(), retired.end());

  const auto unclaimed = [&](const ObjectId& id) {
    if (owned) return !replica.claims.retained(RetentionClass::data, id);
    const auto claims = replica.claims.claims(RetentionClass::data, id);
    return claims.adds.empty() && !claims.removed.empty();
  };
  const auto age_of = [&](const ObjectId& id) -> std::optional<std::chrono::milliseconds> {
    const auto age = replica.data.untouched_for(id);
    return age && *age >= out.older_than ? age : std::nullopt;
  };

  // The pool's walk is not in id order: the smallest ids past the cursor are kept, one more than
  // the page so that it knows whether anything follows it.
  std::set<ObjectId> found;
  StoragePool::Cursor cursor;
  bool walked = false;
  while (!walked) {
    if (stop)
      if (auto why = stop()) {
        out.why = std::move(*why);
        return out;
      }
    const auto id = replica.data.next_object(cursor, walked);
    if (!id) continue;
    if (query.after && *id <= *query.after) continue;
    if (found.size() > limit && *id >= *found.rbegin()) continue;
    if (inventory->referenced(RetentionClass::data, *id) || std::binary_search(retired.begin(), retired.end(), *id)) continue;
    if (!unclaimed(*id) || !age_of(*id)) continue;
    found.insert(*id);
    if (found.size() > limit + 1) found.erase(std::prev(found.end()));
  }

  const bool more = found.size() > limit;
  if (more) found.erase(std::prev(found.end()));
  // A claim, a touch or a delete may have come since each was read.
  std::vector<UnreferencedObject> objects;
  objects.reserve(found.size());
  for (const auto& id : found)
    if (const auto age = age_of(id); age && unclaimed(id)) objects.push_back({id, replica.data.payload_size(id), *age});
  if (auto why = behind()) {
    out.why = std::move(*why);
    return out;
  }
  out.page.items = std::move(objects);
  if (!found.empty()) out.page.next.after = *found.rbegin();
  out.page.stopped = more ? dannan::sched::Stop::budget : dannan::sched::Stop::end;
  out.finished = true;
  return out;
}

}  // namespace dagda::store
