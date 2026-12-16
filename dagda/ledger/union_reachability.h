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
#include <utility>
#include <vector>

#include "dagda/contract/reachability.h"
#include "dagda/export.h"

namespace dagda::ledger {

/// The provider a node's collector runs on: Dagda's own contributor, what the register spaces
/// refer to, always; and an owner's, when one is registered. Dagda always runs the collector
/// (the maintainer's ruling), so no hosted system runs its own.
///
/// While only one contributor is active (no owner, or the spaces' generation zero, none open),
/// every call goes straight to it, unchanged. With both:
///   - referenced DATA and CONTROL are the union of both answers; counted views, retirements and
///     batches are the owner's;
///   - an answer is complete only when both are;
///   - the inventory's stamp and generation() are digests of both generations, and
///     known_generation() is UINT64_MAX while either is behind its newest known, or
///     generation() has moved since the last inventory;
///   - the release head is a digest of both heads, none while either has none; its clock gives
///     each author the lowest clock any contributor listing it gives;
///   - the CONTROL epoch, its hold and tombstone collection are the owner's.
/// With no owner the CONTROL epoch and its hold are the spaces', and there are no tombstones.
///
/// Single owner: the collector's thread calls every operation, and the node calls set_owner()
/// and has_owner() under the same maintenance lock. The contributors outlive it.
class DAGDA_EXPORT UnionReachability final : public contract::ReachabilityProvider {
 public:
  /// Always asks `spaces`; asks an owner once set_owner() names one.
  explicit UnionReachability(contract::ReachabilityProvider& spaces);

  /// The owner's provider, or null for none. The node makes its collector again after a change.
  void set_owner(contract::ReachabilityProvider* owner) noexcept;
  /// Whether an owner's provider is set.
  bool has_owner() const noexcept { return _owner != nullptr; }

  /// The active contributor's, or a digest of both.
  uint64_t generation() override;
  /// The active contributor's, or with both the last inventory's stamp while it is current.
  uint64_t known_generation() override;
  /// The active contributor's answer, or the union of both, stamped with a digest.
  contract::Reachability inventory(const std::function<void()>& pause) override;
  /// The active contributor's, or a digest of both heads.
  std::optional<contract::Hash256> release_head() override;
  /// What a digest release_head() answered refers to, both contributors asked; any other head
  /// goes to the owner, or to the spaces with none.
  contract::Reachability release(const contract::Hash256& head) override;
  /// The owner's; the spaces' with no owner.
  std::optional<contract::ControlEpoch> control_epoch() override;
  /// The owner's; the spaces' with no owner.
  bool within_control_epoch(uint64_t sequence, const std::function<void()>& removal) override;
  /// The owner's; nothing with no owner.
  void collect_garbage(const contract::GarbageCollection& collection) override;

 private:
  // The contributor asked alone; null while both are active.
  contract::ReachabilityProvider* sole();

  contract::ReachabilityProvider& _spaces;
  contract::ReachabilityProvider* _owner = nullptr;
  // The digest release heads answered, each with the owner's and the spaces' heads, newest last.
  std::vector<std::pair<contract::Hash256, std::pair<contract::Hash256, contract::Hash256>>> _releases;
  std::optional<uint64_t> _last_stamp;
};

}  // namespace dagda::ledger
