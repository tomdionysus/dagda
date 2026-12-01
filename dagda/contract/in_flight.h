//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <memory>
#include <set>
#include <vector>

#include "dannan/contract/thread_safety.h"
#include "dannan/net/client.h"

namespace dagda::contract {

// The calls to peers a component is waiting on, so that a stop cancels them (law 4: a stop never
// waits out a call to a peer that does not answer). A waiter then waits on the call's completion
// alone, which Dannan posts by the call's deadline and at once on a cancel: nothing polls a flag.
//
// Thread-safe; nothing here waits.
class InFlightCalls {
 public:
  // Registers a call placed. False when already stopped: the call is cancelled here, and its
  // completion says so.
  bool add(const std::shared_ptr<dannan::net::CallHandle>& call) DANNAN_EXCLUDES(_mutex) {
    if (!call) return true;
    {
      dannan::contract::Lock lock(_mutex);
      if (!_stopped) {
        _calls.insert(call);
        return true;
      }
    }
    call->cancel();
    return false;
  }
  // The call has completed.
  void remove(const std::shared_ptr<dannan::net::CallHandle>& call) DANNAN_EXCLUDES(_mutex) {
    if (!call) return;
    dannan::contract::Lock lock(_mutex);
    _calls.erase(call);
  }
  // Cancels every call registered and every one registered after. Idempotent.
  void stop() DANNAN_EXCLUDES(_mutex) {
    std::vector<std::shared_ptr<dannan::net::CallHandle>> calls;
    {
      dannan::contract::Lock lock(_mutex);
      _stopped = true;
      calls.assign(_calls.begin(), _calls.end());
      _calls.clear();
    }
    for (const auto& call : calls) call->cancel();
  }
  bool stopped() const DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    return _stopped;
  }

 private:
  mutable dannan::contract::Mutex _mutex;
  bool _stopped DANNAN_GUARDED_BY(_mutex) = false;
  std::set<std::shared_ptr<dannan::net::CallHandle>> _calls DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::contract
