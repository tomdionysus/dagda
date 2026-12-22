//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "dagda/export.h"
#include "dannan/context.h"
#include "dannan/crypto/ports.h"
#include "dannan/identity/key_custody.h"
#include "dannan/identity/secure_memory.h"

namespace dagda::domain {

// Domain v1 is Macha's one domain, every node a member (requirement D1). Its
// storage key is derived exactly as Macha derives it, so Macha's objects open
// under it once their tags are migrated: HKDF-SHA256 over the v1 cluster master
// (the SHA-256 of the cluster key file, trailing CR and LF removed), no salt,
// this label, 32 bytes. Only the composition root makes it, from the key file
// loaded as version 1 (SHA-256 and HKDF-SHA256, dannan::identity::cluster_key_v1):
//
//   StorageKey(v1.derive(storage_key_label_v1, 32))
//
// The v2 key (SHA-384) would give another key and the store could not open its
// data, so nothing here takes a ClusterKey.
inline constexpr std::string_view storage_key_label_v1 = "macha/storage/v1";

// Layout v20's storage key: HKDF-SHA384 over the v2 cluster master (the SHA-384
// of the key file), no salt, this label, 32 bytes. The v20 cut re-seals every
// object under it; after the cut the running node's root loads only the v2 file:
//
//   StorageKey(v2.derive(storage_key_label_v2, 32))
inline constexpr std::string_view storage_key_label_v2 = "dagda/storage/2";

// A node's node-local key (requirement D4) is derived from its key custody
// under this label: it exists only on that node and is never wrapped to
// another. Every ledger a node keeps of its own (held tries, claims, reference
// counts) is sealed under it (the maintainer, 2026-11-04 night: "node-local key, one
// rule"), so a blind node needs nothing it does not have.
//
// Until the v20 cut it is the bridge (the maintainer, 2026-12-07): 0.14's derivation,
// HKDF-SHA256 from the seal root (Identity::derive_local_v1, or KeyCustody::derive
// through the Suite's kdf_v1), which the ledgers on disk are sealed under.
// `dagda-migrate --to-v20` re-seals them under Dannan 0.15.0's HKDF-SHA384 derivation.
inline constexpr std::string_view node_local_label = "dagda/node-local/1";

// The key a domain's objects are sealed under, held in secure memory.
// Move-only; read-only once made but for its count of seals, an atomic, so any thread may use it.
class DAGDA_EXPORT StorageKey {
 public:
  // This node's node-local key, from its custody; nothing on a node without
  // custody (it is reported absent, never made up). Waits on nothing.
  static std::optional<StorageKey> derive_node_local(const dannan::Identity& identity);
  // The same key from custody opened outside a node (dagda-migrate), through
  // `kdf_v1`, the root's Suite's (HKDF-SHA256, the bridge).
  static StorageKey derive_node_local(const dannan::identity::KeyCustody& custody, const dannan::crypto::Kdf& kdf_v1);
  // The node-local key, or std::runtime_error saying the node has no custody
  // and so cannot run a store: the ledgers are never sealed under any other
  // key.
  static StorageKey require_node_local(const dannan::Identity& identity);

  // A key already derived. Throws std::invalid_argument unless 32 bytes.
  explicit StorageKey(dannan::identity::Secret key);
  // A moved key keeps its count; the one moved from is not used again.
  StorageKey(StorageKey&& other) noexcept;
  StorageKey& operator=(StorageKey&& other) noexcept;

  // The key, to open with: nothing is counted.
  std::span<const uint8_t, 32> bytes() const noexcept { return std::span<const uint8_t, 32>(_key.reveal().data(), 32); }
  // The key, to seal one thing under a fresh random nonce: counted, because a key takes about
  // 2^32 of those (the nonce finding, 2026-12-13). Every seal under a root key comes here.
  std::span<const uint8_t, 32> sealing() const noexcept {
    _seals.fetch_add(1, std::memory_order_relaxed);
    return bytes();
  }
  // The seals made under this key object since it was made.
  uint64_t seals() const noexcept { return _seals.load(std::memory_order_relaxed); }

 private:
  dannan::identity::Secret _key;
  mutable std::atomic<uint64_t> _seals{0};
};

}  // namespace dagda::domain
