//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/classed_objects.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <chrono>
#include <iterator>
#include <set>
#include <stdexcept>
#include <utility>

#include "dagda/domain/domain_id.h"

namespace dagda::v10 {

namespace {

// The design's names for the two refusals of this half (section 5).
constexpr const char* no_entry = "no_entry";
constexpr const char* no_such_class = "no_such_class";

Refusal refusal(const char* reason, std::string names) {
  Refusal out;
  out.reason = reason;
  out.names = std::move(names);
  return out;
}

void need_deadline(std::chrono::milliseconds deadline, const char* what) {
  if (deadline.count() <= 0) throw std::invalid_argument(std::string(what) + " needs a deadline that is positive");
}

// What more is known of an object not found: final only when every member that may hold a
// copy said twice that it holds none.
template <typename Answer, typename Evidence>
void judge_absence(Answer& out, const std::vector<NodeId>& members, const Evidence& evidence) {
  std::set_difference(members.begin(), members.end(), evidence.absent.begin(), evidence.absent.end(), std::back_inserter(out.unheard));
  // Each said so once and there was no time to ask again: none has been heard to the end.
  if (out.unheard.empty() && !evidence.settled) out.unheard = members;
  if (!out.unheard.empty())
    out.absence = Absence::copies_unreachable;
  else
    out.absence = evidence.claimed ? Absence::named_and_gone : Absence::none;
}

}  // namespace

ContextClassedObjects::ContextClassedObjects(Context::Objects& objects, NodeId self, domain::DomainId domain, std::vector<ObjectClass> classes, Members members)
    : _objects(objects),
      _self(self),
      _domain(domain),
      _classes(std::move(classes)),
      _members(std::move(members)),
      _may_hold(std::make_shared<const std::function<std::vector<NodeId>()>>([self, classes = _classes, members = _members] {
        std::set<NodeId> ids{self};
        for (const auto& object_class : classes)
          for (const auto& id : members(object_class)) ids.insert(id);
        return std::vector<NodeId>(ids.begin(), ids.end());
      })) {
  std::set<std::string> names;
  for (const auto& object_class : _classes) {
    if (object_class.copies == 0) throw std::invalid_argument("object class '" + object_class.name + "' keeps no copies");
    if (object_class.spread == 0 || object_class.spread > object_class.copies)
      throw std::invalid_argument("object class '" + object_class.name + "' has a spread that is not from one to its copies");
    if (!names.insert(object_class.name).second) throw std::invalid_argument("object class '" + object_class.name + "' is named twice");
  }
}

const ObjectClass* ContextClassedObjects::class_of(const std::string& name) const noexcept {
  if (_classes.empty()) return nullptr;
  if (name.empty()) return &_classes.front();
  const auto found = std::find_if(_classes.begin(), _classes.end(), [&](const ObjectClass& object_class) { return object_class.name == name; });
  return found == _classes.end() ? nullptr : &*found;
}

void ContextClassedObjects::write(const domain::DomainId& domain, store::Bytes data, ClassedWrite how, boost::asio::any_io_executor executor,
                                  std::function<void(SpreadEvidence)> done) {
  need_deadline(how.options.deadline, "a classed write");
  const auto refuse = [&](Refusal why) {
    SpreadEvidence out;
    out.refused = std::move(why);
    out.object_class = how.object_class;
    boost::asio::post(executor, [out = std::move(out), done = std::move(done)]() mutable { done(std::move(out)); });
  };
  if (domain != _domain) return refuse(refusal(no_entry, domain::to_string(domain)));
  const auto* object_class = class_of(how.object_class);
  if (object_class == nullptr) return refuse(refusal(no_such_class, how.object_class));

  // Rule 1: the copies sought are bounded by the members that may hold the class, in reach
  // or not, so a node alone seeks one and is not short; a member that is down still counts.
  const uint32_t members = std::max<uint32_t>(1, static_cast<uint32_t>(_members(*object_class).size()));
  const uint32_t wanted = how.spread == 0 ? object_class->spread : std::min(how.spread, object_class->copies);
  const uint32_t sought = std::min(wanted, members);

  auto options = std::move(how.options);
  const auto deadline = options.deadline;
  // `one_node`: the disk that took it, this node's first. `spread`: the copies sought.
  options.ack_level = how.level == WriteLevel::one_node ? Durability::persisted : Durability::replicated;
  options.spread = sought;
  options.object_class = object_class->name;
  _objects.write(std::move(data), std::move(options), deadline, executor,
                 [self = _self, name = object_class->name, members, sought, done = std::move(done)](WriteEvidence evidence) mutable {
                   SpreadEvidence out;
                   out.object_class = std::move(name);
                   out.members = members;
                   out.spread_sought = sought;
                   for (const auto& replica : evidence.replicas)
                     if (replica.state == store::ReplicaState::acknowledged) out.holders.push_back(replica.node);
                   out.spread_reached = static_cast<uint32_t>(out.holders.size());
                   out.here = std::find(out.holders.begin(), out.holders.end(), self) != out.holders.end();
                   // A report, never a refusal: the copies still wanted are owed to prompt
                   // replication and repair.
                   out.short_of_spread = out.spread_reached < out.spread_sought;
                   out.write = std::move(evidence);
                   done(std::move(out));
                 });
}

void ContextClassedObjects::read(const domain::DomainId& domain, const ObjectId& id, ReadOptions options, boost::asio::any_io_executor executor,
                                 std::function<void(ObjectRead)> done) {
  const auto deadline = options.deadline;
  need_deadline(deadline, "a classed read");
  if (domain != _domain) {
    ObjectRead out;
    out.refused = refusal(no_entry, domain::to_string(domain));
    boost::asio::post(executor, [out = std::move(out), done = std::move(done)]() mutable { done(std::move(out)); });
    return;
  }
  options.settle_absence = true;
  _objects.read(id, std::move(options), deadline, executor, [may_hold = _may_hold, done = std::move(done)](ReadResult result) mutable {
    ObjectRead out;
    out.found = static_cast<bool>(result.object);
    if (!out.found) judge_absence(out, (*may_hold)(), result);
    out.result = std::move(result);
    done(std::move(out));
  });
}

void ContextClassedObjects::ensure_local(const domain::DomainId& domain, const ObjectId& id, ReadOptions options, boost::asio::any_io_executor executor,
                                         std::function<void(ObjectLocal)> done) {
  const auto deadline = options.deadline;
  need_deadline(deadline, "making an object local");
  if (domain != _domain) {
    ObjectLocal out;
    out.refused = refusal(no_entry, domain::to_string(domain));
    boost::asio::post(executor, [out = std::move(out), done = std::move(done)]() mutable { done(std::move(out)); });
    return;
  }
  options.settle_absence = true;
  _objects.ensure_local(id, std::move(options), deadline, executor, [may_hold = _may_hold, done = std::move(done)](store::DataLocal local) mutable {
    ObjectLocal out;
    out.here = local.held;
    if (!out.here) judge_absence(out, (*may_hold)(), local);
    out.local = std::move(local);
    done(std::move(out));
  });
}

}  // namespace dagda::v10
