//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/remove.h"

#include <algorithm>
#include <functional>
#include <utility>

#include "dagda/ledger/delete_records.h"

namespace dagda::store {

const char* remove_state_name(RemoveState state) noexcept {
  switch (state) {
    case RemoveState::removed:
      return "removed";
    case RemoveState::absent:
      return "absent";
    case RemoveState::kept_by_claim:
      return "kept_by_claim";
    case RemoveState::kept_referenced:
      return "kept_referenced";
    case RemoveState::refused:
      return "refused";
    case RemoveState::unreachable:
      return "unreachable";
  }
  return "unknown";
}

const RemovedObject* NodeRemoval::object(const ObjectId& id) const noexcept {
  for (const auto& entry : objects)
    if (entry.id == id) return &entry;
  return nullptr;
}

const NodeRemoval* RemoveEvidence::on(const dannan::identity::NodeId& node) const noexcept {
  for (const auto& entry : nodes)
    if (entry.node == node) return &entry;
  return nullptr;
}

RemoveState RemoveEvidence::state(const dannan::identity::NodeId& node, const ObjectId& id) const noexcept {
  const auto* found = on(node);
  const auto* entry = found ? found->object(id) : nullptr;
  return entry ? entry->state : RemoveState::unreachable;
}

size_t RemoveEvidence::removed() const noexcept {
  size_t out = 0;
  for (const auto& node : nodes)
    out += static_cast<size_t>(
        std::count_if(node.objects.begin(), node.objects.end(), [](const RemovedObject& entry) { return entry.state == RemoveState::removed; }));
  return out;
}

std::vector<RemovedObject> remove_here(const RemoveReplica& replica, std::vector<ObjectId> ids, const contract::RetentionClock& observed, std::string* why,
                                       const std::function<bool()>& late) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  std::vector<RemovedObject> out;
  if (ids.empty()) return out;
  out.reserve(ids.size());

  // No claim lands between the check below and the delete: under the guard a
  // claim takes for its presence check and journal write, each object to go is
  // marked, and it unlinks under the mark alone, holding no stripe.
  std::vector<std::pair<size_t, ClaimDeletion>> going;
  contract::ObjectLedger::InventoryHandle inventory;
  bool by_claims = false;
  {
    const auto guard = replica.data.claim_locks().lock(ids);
    if (late && late()) return {};
    // First: once a claim is released, one made before this delete may come again.
    if (replica.deletes.records)
      replica.deletes.records->note(ids, observed, replica.ledger ? replica.ledger->release() : nullptr, replica.deletes.wall->unix_ms());
    (void)replica.claims.release_observed(contract::RetentionClass::data, ids, observed);
    // With no state to ask, whether an object is referenced is what the claims on its copy say.
    by_claims = replica.currency && replica.currency->by_claims();
    // The inventory as published now: what the owner's state refers to on this
    // node. One that could not be read whole may refer to anything, and so may
    // one not yet published (the maintainer, 2026-11-16).
    inventory = !by_claims && replica.ledger ? replica.ledger->inventory() : nullptr;
    // One behind the owner's state may not name what a later commit does.
    if (inventory && replica.currency)
      if (auto behind = replica.currency->behind(*inventory)) {
        inventory = nullptr;
        if (why) *why = std::move(*behind);
      }
    for (const auto& id : ids) {
      RemovedObject entry;
      entry.id = id;
      if (replica.claims.retained(contract::RetentionClass::data, id)) {
        entry.state = RemoveState::kept_by_claim;
        for (const auto& [origin, sequence] : replica.claims.claims(contract::RetentionClass::data, id).adds) entry.claims.push_back({origin, sequence});
        for (const auto& state : replica.claims.named_claims(contract::RetentionClass::data, id))
          if (state.claimed) entry.named.push_back({state.space, state.kind, state.author, state.claimed});
      } else if (by_claims && !replica.claims.released(contract::RetentionClass::data, id)) {
        // Never claimed here: its claims say nothing of it.
        entry.state = replica.data.has(id) ? RemoveState::kept_referenced : RemoveState::absent;
      } else if (by_claims) {
        going.emplace_back(out.size(), replica.data.claim_locks().begin_deleting(id));
      } else if (!inventory || !inventory->complete() || inventory->referenced(contract::RetentionClass::data, id)) {
        entry.state = RemoveState::kept_referenced;
      } else {
        going.emplace_back(out.size(), replica.data.claim_locks().begin_deleting(id));
      }
      out.push_back(std::move(entry));
    }
  }
  // Asked again with every deletion marked, as the sweep does: a state that moved since the
  // decision keeps them all. One made visible after this names an object whose claim the caller's
  // own clock released.
  if (!going.empty() && inventory && replica.currency)
    if (auto behind = replica.currency->behind(*inventory)) {
      for (const auto& [index, deletion] : going) out[index].state = RemoveState::kept_referenced;
      if (why) *why = std::move(*behind);
      return out;
    }
  if (!going.empty() && by_claims && !replica.currency->by_claims()) {
    for (const auto& [index, deletion] : going) out[index].state = RemoveState::kept_referenced;
    if (why) *why = "an owner or a register space came as the delete ran";
    return out;
  }
  for (const auto& [index, deletion] : going) {
    auto& entry = out[index];
    entry.state = replica.data.remove(entry.id) ? RemoveState::removed : RemoveState::absent;
    if (replica.cache) (void)replica.cache->remove(entry.id);
  }
  return out;
}

}  // namespace dagda::store
