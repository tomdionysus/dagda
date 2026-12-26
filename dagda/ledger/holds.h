//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <map>
#include <set>
#include <span>
#include <vector>

#include "dagda/export.h"
#include "dagda/store/object_id.h"
#include "dagda/store/object_lock.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/sched/work.h"

namespace dagda::ledger {

/// The objects this node's running operations hold: ids put or read by a reader or a writer that no
/// head names yet, or names no longer. The sweeps of this node keep what is held. A hold is in this
/// node's memory only: no message is sent for it, and a restart ends it.
///
/// Lock order: an id's claim stripe, then `_mutex`.
class DAGDA_EXPORT Holds {
 public:
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::thread_safe;

  /// `locks`: the claim stripes this node's deletes check under. Outlives this.
  explicit Holds(store::ClaimLocks& locks) : _locks(locks) {}
  Holds(const Holds&) = delete;
  Holds& operator=(const Holds&) = delete;

  /// Whether a running operation holds `id`. A delete asks it under the id's stripe, so no hold
  /// comes between its check and its mark.
  bool held(const store::ObjectId& id) const;

  /// How many ids are held now.
  size_t size() const;

 private:
  friend class Hold;
  std::vector<store::ObjectId> add(std::set<store::ObjectId>& mine, std::span<const store::ObjectId> ids);
  void drop(const std::set<store::ObjectId>& mine) noexcept;

  store::ClaimLocks& _locks;
  mutable dannan::contract::Mutex _mutex;
  /// The holds on each id; an id with none is not kept.
  std::map<store::ObjectId, size_t> _count DANNAN_GUARDED_BY(_mutex);
};

/// One operation's hold, from its construction to its destruction. Single owner.
class DAGDA_EXPORT Hold {
 public:
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::single_owner;

  explicit Hold(Holds& holds) : _holds(holds) {}
  ~Hold() { _holds.drop(_ids); }
  Hold(const Hold&) = delete;
  Hold& operator=(const Hold&) = delete;

  /// Holds `ids` until this goes. Returns those a delete had marked already: such an object may
  /// still be read for a moment and is going, so the caller writes or fetches it again and does not
  /// ask whether it is here. Waits on the state device, for a claim's journal write on the stripe.
  std::vector<store::ObjectId> add(std::span<const store::ObjectId> ids) { return _holds.add(_ids, ids); }

 private:
  Holds& _holds;
  std::set<store::ObjectId> _ids;
};

}  // namespace dagda::ledger
