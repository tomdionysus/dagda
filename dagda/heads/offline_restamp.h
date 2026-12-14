//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

/// @file
/// dagda-restamp's work on a stopped node (TODO/2026-12-13-future-stamp.md, item 3): print an hlc
/// register space's head, or rewrite it with RegisterMap::restamp as one commit on it, its tree nodes
/// in the control store and claimed there under the restamp's dot. Every holder of the space runs it
/// with the same head and `--at`, so each writes the same commit.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include "dagda/domain/domain_id.h"
#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dagda/heads/record.h"
#include "dagda/store/local_store_files.h"
#include "dannan/contract/time_source.h"
#include "dannan/status/log.h"
#include "dannan/status/observation.h"
#include "dannan/storage/file_system.h"
#include "dannan/supervise/startup.h"
#include "dannan/supervise/supervised.h"

namespace dagda::heads {

/// What the tool is pointed at, with the node stopped.
struct DAGDA_EXPORT OfflineRestampTarget {
  std::filesystem::path state;                  ///< Dagda's state directory.
  std::filesystem::path control;                ///< The control store; empty: `<state>/metadata-objects`.
  std::string space;                            ///< The register space's name.
  domain::DomainId domain = domain::domain_v1;  ///< The domain the space is in.
  NodeId self{};                                ///< This node's id, as its disks carry it.
};

/// The keys a running node opens its store with.
struct DAGDA_EXPORT OfflineRestampKeys {
  std::shared_ptr<const domain::StorageKey> content;     ///< The domain's: the space's content and the control store's objects.
  std::shared_ptr<const domain::StorageKey> node_local;  ///< The node's own: the replica's standing and every ledger.
};

/// The process's ports, made by the composition root and lent for the call.
struct DAGDA_EXPORT OfflineRestampPorts {
  dannan::storage::FileSystem& files;             ///< Every directory sync and durable replace.
  store::LocalStoreFiles& store_files;            ///< The control store's pack and object files.
  const dannan::contract::WallClock& wall;        ///< The wall the rewrite must stay at or below.
  const dannan::contract::TimeSource& time;       ///< The steady clock behind the stores' windows.
  dannan::supervise::SupervisedThreads& threads;  ///< The control store's scan.
  dannan::status::Observations& observations;     ///< The control store's barriers.
  dannan::supervise::StartupProgress& progress;   ///< Ticked by the control store's scan.
  dannan::status::ScopedLogger logger;            ///< What the stores log.
};

/// The tool refused, saying why; nothing was written to the space.
class DAGDA_EXPORT OfflineRestampRefused final : public std::runtime_error {
 public:
  /// Takes the reason as std::runtime_error does.
  using std::runtime_error::runtime_error;
};

/// What `--print` shows: the head, the generation a restamp would write, its highest stamp beside
/// the wall, and how many registers are stamped past the wall.
struct DAGDA_EXPORT OfflineRestampView {
  Hash256 head{};           ///< The head's record hash: the same on every holder that converged.
  uint64_t generation = 0;  ///< The generation the restamp commit would have.
  uint64_t highest_ms = 0;  ///< The head's highest stamp, in Unix milliseconds.
  uint64_t wall_ms = 0;     ///< This machine's wall when it was read.
  uint64_t ahead = 0;       ///< Registers stamped past the wall's millisecond.
  /// One line: `head <hex> generation <g> highest_ms <ms> wall_ms <ms> ahead_ms <d> registers_ahead <n>`.
  std::string line() const;
};

/// What a rewrite wrote.
struct DAGDA_EXPORT OfflineRestampResult {
  Hash256 rewrote{};        ///< The head it rewrote.
  Hash256 head{};           ///< The restamp commit's hash: the same on every holder.
  uint64_t generation = 0;  ///< Its generation.
  uint64_t kept = 0;        ///< Registers left as they were.
  uint64_t restamped = 0;   ///< Registers given a new stamp.
  uint64_t highest_ms = 0;  ///< The new head's highest stamp, in Unix milliseconds.
  bool written = false;     ///< False when this head was already the restamp asked for: nothing was written.
  /// What it did, on one line.
  std::string line() const;
};

/// Opens the space read only, under the state's and the control store's locks, and reads its one
/// head. Throws OfflineRestampRefused while a node holds either lock, for a space this state does
/// not hold, one that is not an hlc register space, a head still to be recovered, or more than one
/// head (the node had not converged). Waits on the state device.
DAGDA_EXPORT OfflineRestampView offline_restamp_view(const OfflineRestampTarget& target, const OfflineRestampKeys& keys, OfflineRestampPorts ports);

/// Rewrites the space's head `head` as RegisterMap::restamp does with `at_ms` and the wall, and
/// commits it on that head alone: generation + 1, the head its only parent, its new tree nodes
/// stored and claimed in the control store under the restamp's dot, then accepted with this node
/// as its holder. Throws OfflineRestampRefused for every refusal offline_restamp_view makes, for a
/// `head` that is not the one stored, and for RegisterMap::restamp's own, each before anything is
/// committed. Run again on the head it wrote, with the same `head` and `at_ms`, it writes nothing.
DAGDA_EXPORT OfflineRestampResult offline_restamp(const OfflineRestampTarget& target, const OfflineRestampKeys& keys, OfflineRestampPorts ports,
                                                  const Hash256& head, uint64_t at_ms);

/// The report after a rewrite on this node's hybrid clock ceiling (Dannan's, read by the root): within
/// `max_ahead` of `wall_ms`, a line saying so; past it, that this node's commits stay refused until
/// the wall passes it, at the time named, or the node rejoins under a new identity, and nothing that
/// says the space is clear. `ceiling_ms` none with `sealed` names `dannan-custody ceiling`, which
/// reads a sealed one; none without it says the node has no ceiling. Pure.
DAGDA_EXPORT std::string offline_restamp_ceiling_report(std::optional<uint64_t> ceiling_ms, bool sealed, uint64_t wall_ms, std::chrono::milliseconds max_ahead);

}  // namespace dagda::heads
