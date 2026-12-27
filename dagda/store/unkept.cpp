//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/unkept.h"

#include <algorithm>
#include <exception>
#include <utility>

#include "dagda/store/messages.h"
#include "dagda/store/peer_call.h"

namespace dagda::store {

using contract::RetentionClass;
using dannan::identity::NodeId;
using dannan::membership::NodeRecord;

bool put_again_within(const contract::ClaimStore::Claims& claims, std::chrono::milliseconds grace, uint64_t unix_ms) noexcept {
  if (!claims.put_again_ms) return false;
  return unix_ms < claims.put_again_ms || unix_ms - claims.put_again_ms < static_cast<uint64_t>(std::max<int64_t>(grace.count(), 0));
}

std::optional<std::vector<bool>> unkept_here(const UnkeptReplica& replica, std::span<const ObjectId> ids, std::string& why) {
  const auto inventory = replica.ledger.inventory();
  const auto cannot_tell = [&]() -> std::optional<std::string> {
    if (replica.currency.by_claims()) return "neither an owner nor an open space says what is referred to";
    if (!inventory) return "no inventory published";
    if (!inventory->complete()) return "the inventory is incomplete";
    return replica.currency.behind(*inventory);
  };
  if (auto reason = cannot_tell()) {
    why = std::move(*reason);
    return std::nullopt;
  }
  const auto now = static_cast<uint64_t>(replica.wall.unix_ms());
  std::vector<bool> out;
  out.reserve(ids.size());
  for (const auto& id : ids) {
    // The claims before the time it was put again: a put that claims it in between is seen by its time.
    out.push_back(!replica.claims.retained(RetentionClass::control, id) &&
                  !put_again_within(replica.claims.claims(RetentionClass::control, id), replica.put_again_grace, now) && !replica.held_here(id) &&
                  !inventory->referenced(RetentionClass::control, id));
  }
  // A commit that landed as this was judged may have named one and released its claim since: the
  // inventory is then behind it.
  if (auto reason = cannot_tell()) {
    why = std::move(*reason);
    return std::nullopt;
  }
  return out;
}

UnkeptSurvey::UnkeptSurvey(dannan::Context& context, std::chrono::milliseconds deadline)
    : _context(context), _deadline(deadline), _logger(context.logger("dagda.gc")) {}

std::set<NodeId> UnkeptSurvey::others() const {
  auto out = _context.nodes().members();
  for (const auto& record : _context.nodes().active()) out.insert(record.id);
  out.erase(_context.identity().id());
  return out;
}

std::vector<ObjectId> UnkeptSurvey::unkept(const std::vector<ObjectId>& ids) {
  auto left = ids;
  if (left.empty()) return left;
  const auto asked = others();
  std::vector<NodeRecord> present;
  for (auto& record : _context.nodes().active())
    if (asked.contains(record.id)) present.push_back(std::move(record));
  if (present.size() < asked.size()) {
    _logger.debug("sooner removal: a member is not present; " + std::to_string(ids.size()) + " objects wait their grace");
    return {};
  }
  for (const auto& peer : present) {
    if (!ask(peer, asked, left)) return {};
    if (left.empty()) return left;
  }
  // One that came meanwhile was not asked.
  if (const auto now = others(); !std::includes(asked.begin(), asked.end(), now.begin(), now.end())) return {};
  return left;
}

bool UnkeptSurvey::ask(const NodeRecord& peer, const std::set<NodeId>& asked, std::vector<ObjectId>& ids) {
  std::vector<ObjectId> left;
  for (size_t from = 0; from < ids.size(); from += message::max_unkept_batch) {
    const auto part = std::span<const ObjectId>(ids).subspan(from, std::min<size_t>(message::max_unkept_batch, ids.size() - from));
    const auto outcome =
        call_and_wait(_context, _calls, peer, message::unkept_objects, message::encode_ids(part), dannan::sched::FrameType::speculative, _deadline);
    const auto says = [&](const std::string& what) {
      _logger.debug("sooner removal: " + dannan::identity::to_string(peer.id) + " " + what + "; " + std::to_string(ids.size()) + " objects wait their grace");
      return false;
    };
    if (!outcome.reply) return says("did not answer: " + outcome.failure);
    if (outcome.reply->type != message::unkept_objects_reply) {
      const auto refusal = dannan::net::refusal_of(*outcome.reply);
      return says("gave no answer: " + (refusal ? std::to_string(refusal->status) + " " + refusal->code : std::string("no reason given")));
    }
    message::UnkeptAnswer answer;
    try {
      answer = message::decode_unkept(outcome.reply->payload, part.size());
    } catch (const dannan::net::DecodeError& error) {
      return says(std::string("gave an answer that cannot be read: ") + error.what());
    }
    answer.members.erase(_context.identity().id());
    if (!std::includes(asked.begin(), asked.end(), answer.members.begin(), answer.members.end())) return says("counts a member that was not asked");
    for (size_t i = 0; i < part.size(); ++i)
      if (answer.unkept[i]) left.push_back(part[i]);
  }
  ids = std::move(left);
  return true;
}

}  // namespace dagda::store
