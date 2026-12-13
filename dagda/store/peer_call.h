//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <utility>

#include "dagda/contract/in_flight.h"
#include "dannan/context.h"

namespace dagda::store {

/// Waits for one call's outcome: by its deadline, with the margin that covers only the executor, or
/// at once when a stop gives it through `calls` (law 4: a stop never waits out a call to a peer that
/// does not answer). One wait: nothing polls a flag, and the stop needs no executor to run.
inline dannan::net::CallOutcome await_outcome(const std::shared_ptr<contract::CallWait>& wait, const std::shared_ptr<dannan::net::CallHandle>& handle,
                                              std::chrono::milliseconds deadline, contract::InFlightCalls* calls) {
  dannan::net::CallOutcome out;
  if (auto given = wait->wait_for(deadline + std::chrono::seconds(5))) {
    out = std::move(*given);
  } else {
    if (handle) handle->cancel();
    out.failure = "no answer";
  }
  if (calls) calls->remove(wait);
  return out;
}

/// Routes::call_and_wait that the stop of `calls` ends: answered by the deadline, or at once with a
/// failure once they are stopped, and then no call is placed. Never from one of the io context's threads.
inline dannan::net::CallOutcome call_and_wait(dannan::Context& context, contract::InFlightCalls& calls, const dannan::membership::NodeRecord& target,
                                              dannan::net::MessageType type, dannan::net::Bytes payload, dannan::sched::FrameType frame,
                                              std::chrono::milliseconds deadline, dannan::net::CallWatch watch = {}) {
  if (calls.stopped()) return dannan::net::CallOutcome{std::nullopt, calls.stopping(), {}};
  auto wait = std::make_shared<contract::CallWait>();
  const auto handle = context.routes().call(
      target, type, std::move(payload), frame, deadline, context.time().executor(),
      [wait](dannan::net::CallOutcome outcome) { wait->give(std::move(outcome)); }, watch);
  calls.add(handle, wait);
  return await_outcome(wait, handle, deadline, &calls);
}

}  // namespace dagda::store
