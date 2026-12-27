//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "dagda/export.h"
#include "dagda/store/sealing.h"
#include "dannan/storage/file_system.h"

// The state directory's layout marker, Dagda's because it names the store's
// layout: `<state>/storage-layout` holding "dagda-state-layout-v20 <domain>\n".
// v20 is v19 with claims that name their space: only what the state holds changed, so objects,
// packs and backend markers are v19 still (SealingScheme::v19). The marker moves because an
// older Dagda looks at no other: it would read a claim it does not know as no claim, and free
// what the claim holds.
// Macha's v18 marker ("macha-state-layout-v18") is recognised only to be
// refused: the migration is manual (the maintainer, 2026-11-04 night), by dagda-migrate.
namespace dagda::store {

inline constexpr std::string_view state_layout_v19 = "dagda-state-layout-v19";
inline constexpr std::string_view state_layout_v20 = "dagda-state-layout-v20";

// The marker this store writes for a domain, without its line end: v20's.
DAGDA_EXPORT std::string state_layout_marker(const SealingScheme& sealing);
// Whether a marker's line is one this store opens for the domain: v20's, or the v19 one a
// released Dagda or an older dagda-migrate left, which open_state_layout brings up.
DAGDA_EXPORT bool opens_state_layout(std::string_view line, const SealingScheme& sealing);
// What a run marks a state from its first write to its last: part of it is v18
// and part v19, and neither Macha nor the store may read it as either, since each
// would take the other part for corrupt. Macha refuses any marker but its own.
inline constexpr std::string_view state_layout_going_forward = "dagda-state-layout-going-forward";
inline constexpr std::string_view state_layout_going_back = "dagda-state-layout-going-back";
// The later stage's run on a state whose objects and ledgers are v19: the heads'
// metadata is part way from Macha's `<state>/metadata/` to its space's directory.
inline constexpr std::string_view state_layout_going_forward_heads = "dagda-state-layout-going-forward-heads";

// The reason a v18 state or backend is refused: it names the command that
// migrates it and the state path.
DAGDA_EXPORT std::string migrate_first(const std::filesystem::path& state);

// Accepts the state directory for the scheme's domain. A marked directory
// must name v20 and that domain, or v19 and that domain, when it is marked v20 before
// this returns and so before anything newer is written; an unmarked one must hold none of what a
// store keeps there (Dagda's ledgers, claims, CONTROL objects, backend
// identities, maintenance figures and heads; an older store's metadata,
// survey and repair position), and is then marked: anything else in it is its
// host's (for Macha the state directory is the node's one, Dannan's too), and
// is left alone. A v18 state is refused
// with a reason naming dagda-migrate; anything else is refused too. Nothing
// is changed by a refusal. A missing directory is created first. Call it
// holding the state directory's StorageLock. Waits on the state device. The
// marker is written durably through `files`.
DAGDA_EXPORT void open_state_layout(const std::filesystem::path& state, const SealingScheme& sealing, dannan::storage::FileSystem& files);

}  // namespace dagda::store
