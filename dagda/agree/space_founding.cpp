//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/agree/space_founding.h"

#include <boost/asio/post.hpp>
#include <utility>

namespace dagda::agree {

void message::register_founding_types(dannan::Routes&) {}

class SpaceFounding::Core {};

SpaceFounding::SpaceFounding(Parts, SpaceFoundingOptions) : _core(std::make_shared<Core>()) {}
SpaceFounding::~SpaceFounding() = default;
void SpaceFounding::serve(std::string, std::shared_ptr<DurableStore>) {}
void SpaceFounding::unserve(const std::string&) {}
void SpaceFounding::handle(std::span<const uint8_t>, std::function<void(dannan::net::Bytes)> reply) { reply({}); }
void SpaceFounding::found(std::string, std::chrono::milliseconds, boost::asio::any_io_executor executor, std::function<void(FoundingReport)> done) {
  boost::asio::post(executor, [done = std::move(done)] { done({}); });
}
void SpaceFounding::look(std::string, std::chrono::milliseconds, boost::asio::any_io_executor executor, std::function<void(FoundingReport)> done) {
  boost::asio::post(executor, [done = std::move(done)] { done({}); });
}
std::optional<SpaceState> SpaceFounding::state(const std::string&) const { return std::nullopt; }

}  // namespace dagda::agree
