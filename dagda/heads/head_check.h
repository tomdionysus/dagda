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
#include <optional>
#include <string>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/export.h"
#include "dannan/identity/node_id.h"

// The operator's check for heads that name what nobody holds: releases up to 0.8.6 could accept a commit
// over a CONTROL object no node held, so a standing cluster may have such heads.
namespace dagda::heads {

/// What the members said of one object a head names.
enum class HeadObjectState : uint8_t {
  /// A node has a copy, and that copy opens.
  held = 1,
  /// Every member answered, and none has a copy that opens.
  nobody = 2,
  /// Not known: a member is away, silent, or could not read its own. Never to be read as lost, nor as held.
  unknown = 3,
};

/// One object a head names that is not known to be held.
struct DAGDA_EXPORT HeadObjectFinding {
  /// The name of the head's space; for an owner's own state, its domain.
  std::string space;
  /// The head. None for an owner's state, which is known by its generation.
  std::optional<contract::Hash256> head;
  /// The owner's generation; none for a head.
  std::optional<uint64_t> owner_generation;
  /// The object.
  contract::ObjectId id{};
  /// Its class.
  contract::RetentionClass object_class = contract::RetentionClass::data;
  /// nobody or unknown; one that is held is only counted.
  HeadObjectState state = HeadObjectState::unknown;
  /// Whether it is a node of the head's tree: what lies under it could not be read, and is not in the report.
  bool tree_node = false;
  /// For one not known, the members waited for, in id order.
  std::vector<contract::NodeId> waiting;
};

/// A space, or an owner's state, the check could not read.
struct DAGDA_EXPORT HeadsNotChecked {
  /// The space's name, or its id where this node does not know the name; or the owner's domain.
  std::string space;
  /// Why, in words.
  std::string why;
};

/// What one run of the check found on the spaces open on one node.
struct DAGDA_EXPORT HeadCheckReport {
  /// The objects not known to be held, by space, head, class and id.
  std::vector<HeadObjectFinding> findings;
  /// The spaces not checked: not open here, or their heads could not be read.
  std::vector<HeadsNotChecked> not_checked;
  /// How many spaces were checked, an owner's state counted as one.
  size_t spaces = 0;
  /// How many heads were read, every head of each space.
  size_t heads = 0;
  /// How many of them could not be read to their end, a node of the tree missing.
  size_t heads_cut_short = 0;
  /// How many objects were asked about, each counted once for each head that names it.
  size_t objects = 0;
  /// Whether the run reached its end; false when it was stopped, and then nothing here is whole.
  bool finished = false;

  /// True only when the run ended, every space was checked, every head was read and every object is held.
  bool clean() const { return finished && findings.empty() && not_checked.empty() && heads_cut_short == 0; }
};

/// How long the check may wait.
struct DAGDA_EXPORT HeadCheckOptions {
  /// The longest one question to a member, or one read of a tree node, may take; more than zero.
  std::chrono::milliseconds call{std::chrono::seconds(30)};
};

}  // namespace dagda::heads
