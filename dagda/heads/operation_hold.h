//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/export.h"
#include "dagda/heads/put_numbers.h"
#include "dagda/heads/space.h"
#include "dagda/ledger/holds.h"
#include "dannan/sched/work.h"

namespace dagda::heads {

/// What one running reader or writer keeps on this node until it ends: all that the head it was opened on
/// names, and every id it adds, DATA and CONTROL alike. In this node's memory only: no peer is told, and a
/// restart ends it. Thread-safe, so one hold serves every put of a commit; a commit given a share of it keeps
/// that share and adds nothing to it.
///
/// Lock order: `_ids_mutex`, then an id's claim stripe, then the mutex of ledger::Holds. `_mutex` is held with
/// neither of the first two.
class DAGDA_EXPORT OperationHold {
 public:
  /// Any thread adds; the last share may go on any thread.
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::thread_safe;

  /// Gives the number its puts are claimed under (Space::open_put).
  using Opening = std::function<std::unique_ptr<OpenPut>()>;

  /// Holds `head`, of `space`, and in `holds` what is added. `opening` is asked at the first put, and not at all by a
  /// hold that only reads.
  OperationHold(const SpaceId& space, HeadHold head, std::shared_ptr<ledger::Holds> holds, Opening opening)
      : _space(space), _head(std::move(head)), _holds(std::move(holds)), _ids(*_holds), _opening(std::move(opening)) {}
  /// Not copied: share it.
  OperationHold(const OperationHold&) = delete;
  /// Not assigned.
  OperationHold& operator=(const OperationHold&) = delete;

  /// The view of the head it was opened on.
  const SpaceView& view() const noexcept { return _head.view(); }

  /// Holds `ids` too: called before each is put or fetched, so none goes in between. Returns those a
  /// delete had marked already: put or fetch them again without asking whether they are here. Waits on the
  /// state device, as ledger::Hold::add does. Never once the node has stopped; ending the hold then is safe.
  std::vector<ObjectId> add(std::span<const ObjectId> ids) DANNAN_EXCLUDES(_ids_mutex) {
    dannan::contract::Lock lock(_ids_mutex);
    return _ids.add(ids);
  }

  /// The number every put under this hold is claimed under, the same for all of them; the first to ask
  /// opens it, and it closes when the last share goes. The first waits on the state device, and throws what
  /// Space::open_put() throws, none being open then. Never once the node has stopped.
  PutNumber number() DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    if (!_open) _open = _opening();
    return _open->put();
  }
  /// What a put under this hold is claimed for on every holder: its space, and number(). Waits and throws as
  /// number() does.
  contract::PutClaim claim() DANNAN_EXCLUDES(_mutex) {
    const auto put = number();
    return {_space, put.author, put.number};
  }
  /// number(), where anything was put under this hold; none where nothing was. Any thread; waits on nothing
  /// but a first number being given.
  std::optional<PutNumber> given() const DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    return _open ? std::optional(_open->put()) : std::nullopt;
  }

 private:
  const SpaceId _space;
  HeadHold _head;
  std::shared_ptr<ledger::Holds> _holds;
  dannan::contract::Mutex _ids_mutex;
  ledger::Hold _ids DANNAN_GUARDED_BY(_ids_mutex);
  const Opening _opening;
  mutable dannan::contract::Mutex _mutex;
  std::unique_ptr<OpenPut> _open DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::heads
