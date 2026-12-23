//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/domain/storage_key.h"

#include <stdexcept>
#include <utility>

#include "dannan/identity/crypto.h"

namespace dagda::domain {

std::optional<StorageKey> StorageKey::derive_node_local(const dannan::Identity& identity) {
  if (!identity.has_custody()) return std::nullopt;
  return StorageKey(identity.derive_local_v1(node_local_label));
}

StorageKey StorageKey::derive_node_local(const dannan::identity::KeyCustody& custody, const dannan::crypto::Kdf& kdf_v1) {
  return StorageKey(custody.derive(kdf_v1, node_local_label));
}

StorageKey StorageKey::require_node_local(const dannan::Identity& identity) {
  auto key = derive_node_local(identity);
  if (!key) throw std::runtime_error("this node has no key custody, so no node-local key: it cannot keep a store's ledgers (NodeConfig::custody)");
  return std::move(*key);
}

StorageKey::StorageKey(dannan::identity::Secret key) : _key(std::move(key)) {
  if (_key.size() != 32) throw std::invalid_argument("a storage key is 32 bytes");
}

StorageKey::StorageKey(StorageKey&& other) noexcept : _key(std::move(other._key)), _seals(other._seals.load(std::memory_order_relaxed)) {}

StorageKey& StorageKey::operator=(StorageKey&& other) noexcept {
  _key = std::move(other._key);
  _seals.store(other._seals.load(std::memory_order_relaxed), std::memory_order_relaxed);
  return *this;
}

}  // namespace dagda::domain
