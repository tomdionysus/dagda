//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <stdexcept>

#include "dannan/crypto/ports.h"
#include "dannan/identity/crypto.h"

namespace dagda::domain {

/// The digest of `data` under the hash the root chose, as layout v20's 48-byte value
/// (TODO/2026-12-06-layout-v20.md). A hash of any other size throws std::invalid_argument: an id
/// is never truncated or padded. Waits on nothing; thread-safe as the hash is.
inline dannan::identity::Digest48 digest48(const dannan::crypto::Hash& hash, std::span<const uint8_t> data) {
  if (hash.size() != 48) throw std::invalid_argument("layout v20 needs a 48-byte hash");
  const auto digest = hash.digest(data);
  if (digest.size() != 48) throw std::invalid_argument("layout v20 needs a 48-byte hash");
  dannan::identity::Digest48 out;
  std::copy(digest.begin(), digest.end(), out.bytes.begin());
  return out;
}

}  // namespace dagda::domain
