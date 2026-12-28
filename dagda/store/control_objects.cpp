//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/control_objects.h"

#include <algorithm>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "dagda/store/messages.h"
#include "dagda/store/peer_call.h"
#include "dannan/net/message.h"

namespace dagda::store {

ControlObjectFetch::ControlObjectFetch(dannan::Context& context, LocalStore& control, contract::ClaimStore& claims, ClaimLocks& locks,
                                       std::chrono::milliseconds per_peer, dannan::net::CallWatch watch)
    : _context(context),
      _control(control),
      _claims(claims),
      _claim_locks(locks),
      _per_peer(per_peer),
      _watch(watch),
      _logger(context.logger("dagda.control")) {}

std::string ControlObjectFetch::keep(const message::ControlObject& object) {
  if (!object.claims.empty()) {
    std::map<contract::RetentionDot, std::vector<ObjectId>> by_dot;
    for (const auto& dot : object.claims) by_dot[dot] = {object.id};
    try {
      const auto guard = _claim_locks.lock(std::span<const ObjectId>(&object.id, 1));
      _claims.retain_dots(contract::RetentionClass::control, by_dot);
    } catch (const std::exception& error) {
      return std::string("its claims could not be recorded: ") + error.what();
    }
  }
  return _control.put(object.id, object.data) ? std::string{} : "local control store put failed";
}

bool ControlObjectFetch::pull(const ObjectId& id, const Observer& observe) {
  const auto out = ask_in_turn(id, std::nullopt, observe);
  if (!out.held && !_calls.stopped())
    _logger.warn("control object unavailable id=" + to_string(id) + " peers_asked=" + std::to_string(out.asked.size()) + " last_failure=" + out.why);
  return out.held;
}

ControlLocal ControlObjectFetch::pull_in_turn(const ObjectId& id, std::chrono::milliseconds bound, const Observer& observe) {
  auto out = ask_in_turn(id, bound, observe);
  if (!out.held)
    _logger.debug("control object unavailable id=" + to_string(id) + " peers_asked=" + std::to_string(out.asked.size()) +
                  " bound_ms=" + std::to_string(bound.count()) + " last_failure=" + out.why);
  return out;
}

ControlLocal ControlObjectFetch::ask_in_turn(const ObjectId& id, std::optional<std::chrono::milliseconds> bound, const Observer& observe) {
  ControlLocal out;
  if (_control.valid(id)) {
    out.held = true;
    return out;
  }
  const auto payload = message::encode_id(id);
  const auto self = _context.identity().id();
  auto targets = _context.nodes().active();
  std::erase_if(targets, [&](const auto& target) { return target.id == self; });
  const auto begun = _context.time().now();
  out.why = "no active peer";
  for (size_t index = 0; index < targets.size(); ++index) {
    const auto& target = targets[index];
    if (_calls.stopped()) {
      out.why = "the store is stopping";
      break;
    }
    // Timed on the node's clock, as the estimate it teaches is spent.
    const auto started = _context.time().now();
    auto allowed = _per_peer;
    if (bound) {
      const auto left = *bound - std::chrono::duration_cast<std::chrono::milliseconds>(started - begun);
      allowed = std::min(allowed, left / static_cast<int64_t>(targets.size() - index));
      if (allowed <= std::chrono::milliseconds::zero()) {
        out.why = "no time left to ask " + target.host;
        break;
      }
    }
    out.asked.push_back(target.id);
    const auto outcome = call_and_wait(_context, _calls, target, message::get_control_object, payload, dannan::sched::FrameType::speculative, allowed, _watch);
    if (!outcome.reply) {
      // Macha's transport threw here, and its catch said so (control_objects.cpp:56).
      _logger.debug("control object read " + target.host + ": " + outcome.failure);
      out.why = target.host + ": " + outcome.failure;
      out.given_up.push_back(target.id);
      continue;
    }
    if (outcome.reply->type != message::control_object_reply) {
      // Macha names the reply's type: a refusal is its "error" (control_objects.cpp:37).
      const auto refusal = dannan::net::refusal_of(*outcome.reply);
      if (refusal && refusal->status == 404 && refusal->code == "not_found") out.lacking.push_back(target.id);
      out.why =
          target.host + ": " + (refusal ? std::string("error") : "reply type " + dannan::contract::number_text(static_cast<uint64_t>(outcome.reply->type)));
      continue;
    }
    try {
      const auto object = message::decode_control_object(outcome.reply->payload);
      if (object.id != id || object_id(object.data) != id) {
        _logger.debug("control object read " + target.host + ": integrity failure");
        out.why = target.host + ": integrity failure";
        continue;
      }
      out.bytes += object.data.size();
      if (observe) observe(object.data.size(), _context.time().now() - started);
      out.why = keep(object);
      if (out.why.empty()) {
        out.held = true;
        out.given_up.clear();
        out.lacking.clear();
        break;
      }
    } catch (const std::exception& error) {
      _logger.debug("control object read " + target.host + ": " + error.what());
      out.why = target.host + ": " + error.what();
    }
  }
  std::sort(out.asked.begin(), out.asked.end());
  std::sort(out.given_up.begin(), out.given_up.end());
  std::sort(out.lacking.begin(), out.lacking.end());
  return out;
}

namespace {

// What the calls of one bounded pull give back: the first object that checks, or how many ended.
struct Gathered {
  std::mutex mutex;
  std::condition_variable_any changed;
  std::optional<message::ControlObject> object;
  std::chrono::steady_clock::duration elapsed{};
  size_t ended = 0;
  std::vector<bool> answered;  ///< By call: a reply came. One ended by its own deadline had none.
  std::vector<bool> lacking;   ///< By call: the reply said the peer does not hold the object.
  std::string last_failure = "no answer within the bound";
};

}  // namespace

ControlLocal ControlObjectFetch::fetch_within(const ObjectId& id, std::chrono::milliseconds bound, dannan::sched::FrameType frame, const Observer& observe) {
  ControlLocal out;
  if (_control.valid(id)) {
    out.held = true;
    return out;
  }
  if (_calls.stopped()) {
    out.why = "the store is stopping";
    return out;
  }
  const auto payload = message::encode_id(id);
  const auto self = _context.identity().id();
  // The sample is timed on the node's clock, as the estimate it teaches is spent; the wait's own
  // backstop below waits in real time.
  const auto* clock = &_context.time().source();
  const auto sampled_from = clock->now();
  auto gathered = std::make_shared<Gathered>();
  std::vector<dannan::identity::NodeId> targets;
  for (const auto& target : _context.nodes().active())
    if (target.id != self) targets.push_back(target.id);
  gathered->answered.assign(targets.size(), false);
  gathered->lacking.assign(targets.size(), false);
  std::vector<std::shared_ptr<dannan::net::CallHandle>> calls;
  for (const auto& target : _context.nodes().active()) {
    if (target.id == self) continue;
    const size_t index = calls.size();
    calls.push_back(_context.routes().call(target, message::get_control_object, payload, frame, bound, _context.time().executor(),
                                           [gathered, index, id, host = target.host, clock, sampled_from](dannan::net::CallOutcome outcome) {
                                             std::string failure;
                                             std::optional<message::ControlObject> object;
                                             bool lacking = false;
                                             if (!outcome.reply) {
                                               failure = host + ": " + outcome.failure;
                                             } else if (outcome.reply->type != message::control_object_reply) {
                                               const auto refusal = dannan::net::refusal_of(*outcome.reply);
                                               lacking = refusal && refusal->status == 404 && refusal->code == "not_found";
                                               failure = host + ": " + (refusal ? std::string("error") : "reply type");
                                             } else {
                                               try {
                                                 auto decoded = message::decode_control_object(outcome.reply->payload);
                                                 if (decoded.id == id && object_id(decoded.data) == id)
                                                   object = std::move(decoded);
                                                 else
                                                   failure = host + ": integrity failure";
                                               } catch (const std::exception& error) {
                                                 failure = host + ": " + error.what();
                                               }
                                             }
                                             {
                                               std::lock_guard lock(gathered->mutex);
                                               ++gathered->ended;
                                               if (index < gathered->answered.size()) gathered->answered[index] = outcome.reply.has_value();
                                               if (index < gathered->lacking.size()) gathered->lacking[index] = lacking;
                                               if (object && !gathered->object) {
                                                 gathered->object = std::move(object);
                                                 gathered->elapsed = clock->now() - sampled_from;
                                               } else if (!failure.empty()) {
                                                 gathered->last_failure = failure;
                                               }
                                             }
                                             gathered->changed.notify_all();
                                           }));
  }
  if (calls.empty()) {
    _logger.debug("control object unavailable id=" + to_string(id) + ": no active peer");
    out.why = "no active peer";
    return out;
  }
  std::optional<message::ControlObject> object;
  std::chrono::steady_clock::duration elapsed{};
  std::string last_failure;
  std::vector<bool> answered;
  std::vector<bool> lacking;
  const auto stop = _stop.get_token();
  {
    // Each call's own deadline ends it, but its completion is posted to an executor that may not
    // run while this thread waits (a simulated world's delivery thread is this one), so the wait
    // holds its own bound too.
    std::unique_lock lock(gathered->mutex);
    gathered->changed.wait_for(lock, stop, bound, [&] { return gathered->object || gathered->ended == calls.size(); });
    object = gathered->object;
    elapsed = gathered->elapsed;
    last_failure = gathered->last_failure;
    answered = gathered->answered;
    lacking = gathered->lacking;
  }
  for (const auto& call : calls) call->cancel();
  out.asked = targets;
  std::sort(out.asked.begin(), out.asked.end());
  if (object) {
    out.bytes = object->data.size();
    if (observe) observe(object->data.size(), elapsed);
    last_failure = keep(*object);
    if (last_failure.empty()) {
      out.held = true;
      return out;
    }
  }
  // Not held: whoever had not answered when the wait ended was given up on.
  for (size_t index = 0; index < targets.size(); ++index) {
    if (!answered[index]) out.given_up.push_back(targets[index]);
    if (lacking[index]) out.lacking.push_back(targets[index]);
  }
  std::sort(out.given_up.begin(), out.given_up.end());
  std::sort(out.lacking.begin(), out.lacking.end());
  if (stop.stop_requested()) {
    out.why = "the store is stopping";
    return out;
  }
  out.why = last_failure;
  _logger.warn("control object unavailable id=" + to_string(id) + " peers_asked=" + std::to_string(calls.size()) +
               " bound_ms=" + std::to_string(bound.count()) + " last_failure=" + last_failure);
  return out;
}

}  // namespace dagda::store
