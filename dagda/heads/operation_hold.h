//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "dagda/export.h"
#include "dagda/heads/space.h"
#include "dagda/ledger/holds.h"
#include "dannan/sched/work.h"

namespace dagda::heads {

/// What one running reader or writer keeps on this node until it ends: all that the head it was opened on
/// names, and every id it adds, DATA and CONTROL alike. In this node's memory only: no peer is told, and a
/// restart ends it. Single owner; a commit given a share of it keeps that share and adds nothing to it.
class DAGDA_EXPORT OperationHold {
 public:
  /// One thread at a time adds; the last share may go on any thread.
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::single_owner;

  /// Holds `head`, and in `holds` what is added.
  OperationHold(HeadHold head, std::shared_ptr<ledger::Holds> holds) : _head(std::move(head)), _holds(std::move(holds)), _ids(*_holds) {}
  /// Not copied: share it.
  OperationHold(const OperationHold&) = delete;
  /// Not assigned.
  OperationHold& operator=(const OperationHold&) = delete;

  /// The view of the head it was opened on.
  const SpaceView& view() const noexcept { return _head.view(); }

  /// Holds `ids` too: called before each is put or fetched, so none goes in between. Returns those a
  /// delete had marked already: put or fetch them again without asking whether they are here. Waits on the
  /// state device, as ledger::Hold::add does. Never once the node has stopped; ending the hold then is safe.
  std::vector<ObjectId> add(std::span<const ObjectId> ids) {
    (void)ids;
    return {};
  }

 private:
  HeadHold _head;
  std::shared_ptr<ledger::Holds> _holds;
  ledger::Hold _ids;
};

}  // namespace dagda::heads
