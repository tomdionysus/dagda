//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>

#include "dagda/contract/claim_store.h"
#include "dagda/contract/horizon.h"
#include "dagda/export.h"
#include "dagda/store/local_store.h"
#include "dagda/store/storage_pool.h"
#include "dannan/contract/thread_safety.h"

namespace dagda::ledger {

/// Counts the copies this node keeps only because it cannot tell which space a claim on them speaks for. Such a claim
/// names no space, and its author is not known to be exactly one space's own: no listing releases it, so the copy
/// stays until a delete names it or its author is proved. It frees nothing and records nothing: it shows the cost.
///
/// look() has one owner, the collector; figures() is thread-safe.
class DAGDA_EXPORT UnplacedClaims {
 public:
  using ListingHandle = std::shared_ptr<const contract::ReleaseHorizon>;

  /// What the last whole walk found.
  struct Figures {
    /// Copies kept so, DATA and CONTROL.
    uint64_t objects = 0;
    /// Their bytes on this node, as stored.
    uint64_t bytes = 0;
    /// When the one longest untouched was last written, in Unix ms; zero with none.
    uint64_t oldest_unix_ms = 0;
    /// Equal when all three are.
    bool operator==(const Figures&) const = default;
  };

  /// Reads the claims and the copies; all three outlive it.
  UnplacedClaims(const contract::ClaimStore& claims, const store::StoragePool& data, const store::LocalStore& control);

  static constexpr dannan::sched::Waits look_waits = dannan::sched::local_waits | dannan::sched::Waits::data_device;
  /// Looks at up to `limit` claimed objects from where the last call stopped, DATA and then CONTROL, by `listing`;
  /// without one it does nothing. Counted is a copy untouched for longer than `grace` that the listing does not name,
  /// with a claim on it that names no space, is not behind the listing's clock and is by no one space's own author.
  /// The walk that reaches the last claim publishes its figures.
  void look(const ListingHandle& listing, size_t limit, uint64_t now_unix_ms, std::chrono::milliseconds grace) DANNAN_EXCLUDES(_mutex);

  /// What the last whole walk found; zeros before the first.
  Figures figures() const DANNAN_EXCLUDES(_mutex);

 private:
  bool unplaced(contract::RetentionClass, const contract::ObjectId&) const;

  const contract::ClaimStore& _claims;
  const store::StoragePool& _data;
  const store::LocalStore& _control;
  // The last listing asked about, and the authors it gives as exactly one space's own.
  ListingHandle _listing;
  std::set<contract::NodeId> _placed;
  // Where the walk goes on from.
  contract::RetentionClass _at = contract::RetentionClass::data;
  std::optional<contract::ObjectId> _cursor;
  Figures _walk;
  mutable dannan::contract::Mutex _mutex;
  Figures _figures DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::ledger
