//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include "dannan/crypto/ports.h"
#include "dannan/identity/node_id.h"

namespace dagda::contract {

/// The origin of every shadow claim: the ordinary claim an object holds beside its claims that name a
/// space, so that a build that knows no such claims still reads it as claimed. It is no author's and
/// no node's: draw_author() never gives it, a node whose id it is does not start, and a head whose
/// clock lists it is refused.
inline constexpr dannan::identity::NodeId shadow_origin{{'d', 'a', 'g', 'd', 'a', '.', 's', 'h', 'a', 'd', 'o', 'w', '.', 'v', '1', 0}};

/// A new author's id, drawn from `entropy`: never shadow_origin. Waits on nothing; as thread-safe as `entropy`.
inline dannan::identity::NodeId draw_author(dannan::crypto::Entropy& entropy) { return dannan::identity::NodeId::random(entropy); }

}  // namespace dagda::contract
