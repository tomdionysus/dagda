//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <istream>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>

#include "dagda/domain/domain_id.h"
#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dagda/heads/record.h"

// How a head space's files are sealed (the plan's section 4.1). Pure, waits on
// nothing and thread-safe, but for next_frame_from, which reads a file.
//
// A sealed file: magic, nonce 12, tag 16, u32 length, ciphertext. A journal or
// history frame: u32 length, then nonce 12, tag 16, u32 length, ciphertext. Macha's
// forms at 9a08846; the associated data is v19's.
namespace dagda::heads {

using Magic = std::array<uint8_t, 8>;

// A file's own magic, named by the owner of the space, and kept in the file.
struct DAGDA_EXPORT ReplicaMagics {
  Magic checkpoint{};
  Magic journal{};
  Magic history{};
  Magic heads{};
  Magic author{};
  Magic set_aside{};
};

// A space's identity: SHA-256("dagda/space/1" || domain id || name).
using SpaceId = Hash256;
DAGDA_EXPORT SpaceId space_id(const domain::DomainId& domain, std::string_view name);
// Its layout v20 id (TODO/2026-12-06-layout-v20.md): SHA-384("dagda/space/2" ||
// domain id || name) under the hash the root chose. Throws std::invalid_argument
// unless the hash is 48 bytes. Waits on nothing; thread-safe.
DAGDA_EXPORT dannan::identity::Digest48 space_id_v20(const dannan::crypto::Hash& hash, const domain::DomainId& domain, std::string_view name);
// <state>/heads/<space id hex>
DAGDA_EXPORT std::filesystem::path space_directory(const std::filesystem::path& state, const SpaceId& space);
// The names of the head-space directories in `state` (the ids' hex), opened or not. Throws where they cannot be listed.
DAGDA_EXPORT std::set<std::string> space_directories(const std::filesystem::path& state);
// Where Macha's metadata (0.93.x) lies until `dagda-migrate --heads` moves it to
// its space: <state>/metadata, and its cache seed <cache>/metadata/current.meta.
DAGDA_EXPORT std::filesystem::path machas_metadata_directory(const std::filesystem::path& state);
DAGDA_EXPORT std::filesystem::path machas_metadata_seed(const std::filesystem::path& cache);

// The associated data a magic seals under. A parameter so a reader can be given
// another layout's (S7's migration, and Macha's frames as a byte proof).
using AadRule = std::function<Bytes(const Magic&)>;
// "dagda/heads/19" || domain id || space id || magic: every sealed file of a space.
DAGDA_EXPORT AadRule replica_aad(const domain::DomainId& domain, const SpaceId& space);
// "dagda/seed/19" || domain id || space id || magic: the cache seed.
DAGDA_EXPORT Bytes seed_aad(const domain::DomainId& domain, const SpaceId& space, const Magic& magic);

DAGDA_EXPORT Bytes seal_file(const domain::StorageKey& key, const Magic& magic, std::span<const uint8_t> aad, std::span<const uint8_t> plaintext);
// Throws std::runtime_error ("bad file header", or the open's own) or DecodeError
// for anything but a whole file of that magic that opens.
DAGDA_EXPORT Bytes open_file(const domain::StorageKey& key, const Magic& magic, std::span<const uint8_t> aad, std::span<const uint8_t> file);

DAGDA_EXPORT Bytes seal_frame(const domain::StorageKey& key, std::span<const uint8_t> aad, std::span<const uint8_t> plaintext);

// A frame's envelope as a reader finds it: the bytes after the length.
struct DAGDA_EXPORT FrameEnvelope {
  std::array<uint8_t, 12> nonce{};
  std::array<uint8_t, 16> tag{};
  Bytes ciphertext;
};
// Throws DecodeError for a malformed envelope. Opening it is separate, because the
// journal's reader says different things of an envelope that will not parse and a
// seal that will not open. History's reader asks only whether it opens: open_frame.
DAGDA_EXPORT FrameEnvelope parse_frame_envelope(std::span<const uint8_t> envelope);
DAGDA_EXPORT Bytes open_frame_envelope(const domain::StorageKey& key, std::span<const uint8_t> aad, const FrameEnvelope& envelope);

// No history frame is longer than this, whatever a length word says.
inline constexpr uint64_t max_history_frame_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;

// The envelope opened, or nothing: whatever stopped it, its length word is not
// evidence of where the next frame starts.
DAGDA_EXPORT std::optional<Bytes> open_frame(const domain::StorageKey& key, std::span<const uint8_t> aad, std::span<const uint8_t> envelope);

// The next offset at or after `from` in a file of frames holding a frame that
// authenticates, Macha's next_history_frame at 98b816d: a length word is outside the
// AEAD, so this is how a reader finds its place after damage. Nothing when none does.
// A disk that does not answer says nothing about what is on it, so that is not the same
// answer: `read_failed` is set, and a reader must cut nothing on it.
//
// Reads the stream, a 1 MiB window at a time, so it waits on that disk; not thread-safe
// over one stream. Linear in the bytes it passes: the two length fields rule out nearly
// every position before any AES work, and only a position that passes them reads a
// frame, up to the length it claims. `pause`, if given, runs per window and may throw
// to stop the walk.
DAGDA_EXPORT std::optional<uint64_t> next_frame_from(std::istream& file, uint64_t file_size, uint64_t from, uint64_t max_frame,
                                                     const std::function<std::optional<Bytes>(std::span<const uint8_t>)>& open, bool& read_failed,
                                                     const std::function<void()>& pause = {});

// The same over a file and a layout's key and associated data, for S7's migration and
// the comparison tool. A read that fails throws, so it can never read as nothing later.
// Thread-safe.
DAGDA_EXPORT std::optional<uint64_t> next_frame_from(const std::filesystem::path& path, uint64_t file_size, uint64_t from, const domain::StorageKey& key,
                                                     std::span<const uint8_t> aad, const std::function<void()>& pause = {});

}  // namespace dagda::heads
