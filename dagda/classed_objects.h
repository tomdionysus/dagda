//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dagda/context_v10.h"

namespace dagda::v10 {

/// ClassedObjects over the objects of the one domain a node holds (design 3.4). A write
/// at `one_node` answers when this node holds the object durably; at `spread`, when the
/// copies sought hold or no further copy can be had by the deadline. Either way it
/// reports what it reached, and a shortfall is never a refusal: the copies still wanted
/// are owed to prompt replication and repair. A write is refused only where it could not
/// happen at all: `no_entry` for a domain this node does not hold, `no_such_class` for a
/// class the domain has not.
class DAGDA_EXPORT ContextClassedObjects final : public ClassedObjects {
 public:
  /// The members that may hold a copy of a class now, in reach or not: the agreed list's, by
  /// the class's capability, and any that has lost the capability and may not have drained its
  /// copies yet. Each once, this node among them on a node that stores. Its size bounds the
  /// copies a write seeks.
  using Members = std::function<std::vector<NodeId>(const ObjectClass&)>;

  /// `objects` is the node's and must outlive this. `self` is this node, `domain` the domain
  /// it holds, `classes` that domain's classes, the first being the one an empty name means;
  /// none, and every write is refused `no_such_class`. `members` is asked at each call.
  /// Throws std::invalid_argument for a class with no copies, a spread of nought or above
  /// its copies, or a name another class has.
  ContextClassedObjects(Context::Objects& objects, NodeId self, domain::DomainId domain, std::vector<ObjectClass> classes, Members members);

  /// Writes `data` under its SHA-256 in the class `how` names, and completes on `executor`,
  /// never inline. Throws std::invalid_argument for a deadline that is not positive: no
  /// write waits without one. Waits as Context::Objects::write_waits says. Thread-safe.
  void write(const domain::DomainId& domain, store::Bytes data, ClassedWrite how, boost::asio::any_io_executor executor,
             std::function<void(SpreadEvidence)> done) override;
  /// Reads an object and completes on `executor`, never inline. Not found, the members that
  /// answered are asked a second time within the deadline (ReadOptions::settle_absence, set
  /// here), and the members are those `members` gives when the answer comes, so one retired
  /// meanwhile is not waited for. `copies_unreachable` names those that did not say, both times,
  /// that they hold no copy: down, silent, with a disk offline, or not asked twice in the time.
  /// `named_and_gone` is a claim on the object held by a member. Throws std::invalid_argument
  /// for a deadline that is not positive. Thread-safe.
  void read(const domain::DomainId& domain, const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
            std::function<void(ObjectRead)> done) override;
  /// Makes an object local and completes on `executor`, never inline; answers as read does.
  /// Throws std::invalid_argument for a deadline that is not positive. Thread-safe.
  void ensure_local(const domain::DomainId& domain, const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline,
                    boost::asio::any_io_executor executor, std::function<void(ObjectLocal)> done) override;

 private:
  // The class `name` names; null when the domain has none of that name.
  const ObjectClass* class_of(const std::string& name) const noexcept;

  Context::Objects& _objects;
  const NodeId _self;
  const domain::DomainId _domain;
  const std::vector<ObjectClass> _classes;
  const Members _members;
  // Every member that may hold a copy in the domain, whatever its class, sorted, this node
  // among them. Shared, so a read in flight needs nothing of this object.
  const std::shared_ptr<const std::function<std::vector<NodeId>()>> _may_hold;
};

}  // namespace dagda::v10
