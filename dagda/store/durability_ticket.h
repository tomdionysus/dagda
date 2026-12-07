//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <compare>
#include <cstdint>

#include "dagda/export.h"
#include "dannan/identity/node_id.h"
#include "dannan/net/codec.h"

namespace dagda::store {

/// What a deferred write hands back (requirement S15): the generation that makes it durable, bound
/// to the process that issued it (Dannan's durability epoch, fresh on every start), the durability
/// domain and the backend incarnation that took it. A ticket from an old process or a re-mounted
/// disk names nothing current, so it satisfies nothing.
struct DAGDA_EXPORT DurabilityTicket {
  dannan::identity::NodeId epoch;  ///< The issuing process's durability epoch.
  uint64_t domain = 0;             ///< The durability domain that took the write.
  uint64_t generation = 0;         ///< The domain's generation that makes the write durable.
  uint64_t backend_instance = 0;   ///< The backend incarnation that took it.

  /// Whether it names a domain and an incarnation at all.
  bool valid() const noexcept { return domain && backend_instance; }
  /// Whether it was issued by this process (`current_epoch`) for this domain of this backend
  /// incarnation.
  bool names(const dannan::identity::NodeId& current_epoch, uint64_t current_domain, uint64_t current_backend_instance) const noexcept {
    return valid() && epoch == current_epoch && domain == current_domain && backend_instance == current_backend_instance;
  }

  /// Ordered field by field.
  auto operator<=>(const DurabilityTicket&) const = default;
};

/// Writes protocol 23's form, the put_object_deferred reply and the head of an
/// object_durability_barrier request: epoch (16 bytes), then domain, generation and backend
/// instance, each a big-endian u64.
DAGDA_EXPORT void encode(dannan::net::Writer& writer, const DurabilityTicket& ticket);
/// Reads that form. Throws dannan::net::DecodeError on truncated input.
DAGDA_EXPORT DurabilityTicket decode_durability_ticket(dannan::net::Reader& reader);

}  // namespace dagda::store
