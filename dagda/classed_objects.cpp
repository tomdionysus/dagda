//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/classed_objects.h"

#include <boost/asio/post.hpp>
#include <utility>

namespace dagda::v10 {

// The skeleton: every call answers an empty value on the caller's executor. The tests of
// context_classed_objects_test.cpp say what each must answer.

ContextClassedObjects::ContextClassedObjects(Context::Objects& objects, NodeId self, domain::DomainId domain, std::vector<ObjectClass> classes, Members members)
    : _objects(objects), _self(self), _domain(domain), _classes(std::move(classes)), _members(std::move(members)) {}

const ObjectClass* ContextClassedObjects::class_of(const std::string&) const noexcept { return nullptr; }

void ContextClassedObjects::write(const domain::DomainId&, store::Bytes, ClassedWrite, boost::asio::any_io_executor executor,
                                  std::function<void(SpreadEvidence)> done) {
  boost::asio::post(executor, [done = std::move(done)]() mutable { done(SpreadEvidence{}); });
}

void ContextClassedObjects::read(const domain::DomainId&, const ObjectId&, ReadOptions, std::chrono::milliseconds, boost::asio::any_io_executor executor,
                                 std::function<void(ObjectRead)> done) {
  boost::asio::post(executor, [done = std::move(done)]() mutable { done(ObjectRead{}); });
}

void ContextClassedObjects::ensure_local(const domain::DomainId&, const ObjectId&, ReadOptions, std::chrono::milliseconds,
                                         boost::asio::any_io_executor executor, std::function<void(ObjectLocal)> done) {
  boost::asio::post(executor, [done = std::move(done)]() mutable { done(ObjectLocal{}); });
}

}  // namespace dagda::v10
