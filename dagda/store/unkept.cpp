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

bool put_again_within(const contract::ClaimStore::Claims&, std::chrono::milliseconds, uint64_t) noexcept { return false; }

std::optional<std::vector<bool>> unkept_here(const UnkeptReplica&, std::span<const ObjectId> ids, std::string&) { return std::vector<bool>(ids.size(), true); }

UnkeptSurvey::UnkeptSurvey(dannan::Context& context, std::chrono::milliseconds deadline)
    : _context(context), _deadline(deadline), _logger(context.logger("dagda.gc")) {}

std::set<NodeId> UnkeptSurvey::others() const { return {}; }

std::vector<ObjectId> UnkeptSurvey::unkept(const std::vector<ObjectId>& ids) { return ids; }

bool UnkeptSurvey::ask(const NodeRecord&, const std::set<NodeId>&, std::vector<ObjectId>&) { return true; }

}  // namespace dagda::store
