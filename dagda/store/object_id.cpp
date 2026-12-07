//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/object_id.h"

#include "dagda/domain/digest48.h"
#include "dannan/encoding/base.h"

namespace dagda::store {

ObjectId object_id(std::span<const uint8_t> plaintext) { return dannan::identity::sha256(plaintext); }

dannan::identity::Digest48 object_id_v20(const dannan::crypto::Hash& hash, std::span<const uint8_t> plaintext) { return domain::digest48(hash, plaintext); }

std::string to_string(const ObjectId& id) { return dannan::encoding::hex(id.bytes); }

}  // namespace dagda::store
