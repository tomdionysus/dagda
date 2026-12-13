//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "dagda/export.h"
#include "dannan/crypto/ports.h"
#include "dannan/identity/crypto.h"

namespace dagda::store {

/// Bytes, Dannan's: an object's plaintext, a payload, a key.
using Bytes = dannan::identity::Bytes;

/// An object's name: the SHA-256 of its plaintext (requirement S1), Dannan's Hash256 byte for byte,
/// so ids, their order and their hex are Macha's.
using ObjectId = dannan::identity::Hash256;

/// The id of `plaintext`: its SHA-256. Waits on nothing; thread-safe.
DAGDA_EXPORT ObjectId object_id(std::span<const uint8_t> plaintext);

/// The id `plaintext` takes in layout v20 (TODO/2026-12-06-layout-v20.md): its SHA-384, under the
/// hash the root chose. The prepare phase maps v19 ids to these before the cut. Throws
/// std::invalid_argument unless the hash is 48 bytes. Waits on nothing; thread-safe.
DAGDA_EXPORT dannan::identity::Digest48 object_id_v20(const dannan::crypto::Hash& hash, std::span<const uint8_t> plaintext);

/// The id as sixty-four lowercase hex digits.
DAGDA_EXPORT std::string to_string(const ObjectId& id);

}  // namespace dagda::store
