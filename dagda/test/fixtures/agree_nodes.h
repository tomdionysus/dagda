//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "dagda/agree/durable_store.h"
#include "dagda/agree/space_founding.h"
#include "dagda/test/fixtures/crypto.h"
#include "dagda/test/fixtures/ledger.h"
#include "dannan/agree/agreement.h"
#include "dannan/net/message.h"
#include "dannan/net/progress.h"
#include "dannan/test/fixtures/sim/disk.h"
#include "dannan/test/fixtures/sim/world.h"

namespace dagda::test {

// Nodes that agree over one space, each keeping its votes in a DurableStore on a simulated disk of
// its own. Dannan's real Agreement runs on each, over the world's time; a message takes 5 ms, or is
// lost where the link is cut. A node hears the adverts of the running nodes it can hear from, and no
// others: what a node knows of the rest is part of what these cases are about, so it is not given
// for nothing as in Dannan's own simulated cluster.
class AgreeNodes {
 public:
  static constexpr const char* space = "space";
  static constexpr uint32_t slots = 2;

  // `size` nodes, the first `genesis` of them the genesis set. None runs until started.
  AgreeNodes(size_t size, size_t genesis, uint64_t seed = 7) : world(seed), _time(world) {
    std::vector<dannan::identity::NodeId> founders;
    for (size_t i = 0; i < size; ++i) {
      auto node = std::make_unique<Node>();
      node->id.bytes[15] = static_cast<uint8_t>(i + 1);
      node->disk = std::make_unique<dannan::test::sim::Disk>(world.random);
      if (i < genesis) founders.push_back(node->id);
      _nodes.push_back(std::move(node));
    }
    _genesis = dannan::agree::ReplicaSet::of(std::move(founders), 0);
  }
  // The stores' last disk work ends while the disks are there.
  ~AgreeNodes() {
    for (size_t i = 0; i < _nodes.size(); ++i) stop(i);
  }
  AgreeNodes(const AgreeNodes&) = delete;
  AgreeNodes& operator=(const AgreeNodes&) = delete;

  // Node `i` starts from what its disk holds. `fresh` as a host passes it: this node id has never
  // voted here.
  void start(size_t i, bool fresh) {
    auto& node = *_nodes.at(i);
    agree::DurableStoreOptions options;
    options.fresh = fresh;
    node.store = std::make_shared<agree::DurableStore>(
        agree::DurableStore::Parts{*node.disk, "/state/agree/space", key_of(static_cast<uint8_t>(i + 1)), domain::domain_v1, space, world.io.get_executor(),
                                   world.io.get_executor(), dannan::status::ScopedLogger(sink, "agree"), crypto.dannan()},
        agree::DurableStore::Codec{}, options);
    dannan::identity::NodeId epoch;
    for (auto& byte : epoch.bytes) byte = static_cast<uint8_t>(world.random.next());
    node.agreement = std::make_unique<dannan::agree::Agreement>(
        world.io.get_executor(), node.id, epoch, dannan::agree::Agreement::Table{slots, _genesis},
        [this, i](const dannan::identity::NodeId& to, dannan::net::MessageType type, dannan::net::Bytes payload, std::chrono::milliseconds deadline,
                  std::chrono::milliseconds silence, dannan::net::Progress, Answer done) {
          // A message arrives whole or not at all here, so silence is time without the answer.
          send(i, index(to), type, std::move(payload), silence.count() > 0 ? std::min(deadline, silence) : deadline, std::move(done));
        },
        [this](const dannan::identity::NodeId& node, const std::string&) { return _nodes.at(index(node))->serves; }, &_time,
        [this](std::chrono::milliseconds after, std::function<void()> task) { return world.schedule_cancel(after, std::move(task)); },
        [this, i](const std::string& key, std::optional<dannan::net::Bytes> value) {
          if (value)
            _adverts[{i, key}] = std::move(*value);
          else
            _adverts.erase({i, key});
        },
        [this, i](const std::string& key) {
          std::vector<std::pair<dannan::identity::NodeId, dannan::net::Bytes>> out;
          for (const auto& [at, value] : _adverts)
            if (at.second == key && up(at.first) && !_cut.contains({at.first, i})) out.emplace_back(id(at.first), value);
          return out;
        });
    if (node.serves) node.agreement->serve(space, space, node.store);
    std::vector<dannan::identity::NodeId> genesis = _genesis.nodes;
    node.founding = std::make_unique<agree::SpaceFounding>(agree::SpaceFounding::Parts{
        node.id,
        [this, i] {
          if (const auto known = _known.find(i); known != _known.end()) return known->second;
          const auto every = every_id();
          std::set<dannan::identity::NodeId> out(every.begin(), every.end());
          for (const auto& gone : _retired) out.erase(gone);
          return out;
        },
        std::move(genesis),
        [this, i](const dannan::identity::NodeId& to, dannan::net::MessageType type, dannan::net::Bytes payload, std::chrono::milliseconds deadline,
                  agree::SpaceFounding::Answer done) {
          send(
              i, index(to), type, std::move(payload), deadline,
              [done = std::move(done)](std::optional<dannan::net::Bytes> reply, dannan::agree::Unanswered why) { done(std::move(reply), std::move(why.why)); });
        },
        [this](std::chrono::milliseconds after, std::function<void()> task) { world.after(static_cast<uint64_t>(after.count()), std::move(task)); },
        [this] { return _time.now(); },
        [agreement = node.agreement.get(), this](std::string name, std::chrono::milliseconds deadline, std::function<void(dannan::agree::Outcome)> done) {
          agreement->found(std::move(name), deadline, world.io.get_executor(), std::move(done));
        },
        world.io.get_executor(), crypto.dannan().entropy, dannan::status::ScopedLogger(sink, "founding")});
    if (node.serves) node.founding->serve(space, node.store);
  }
  // Node `i` stops: its adverts go, and its disk keeps what was synced.
  void stop(size_t i) {
    auto& node = *_nodes.at(i);
    node.founding.reset();
    node.agreement.reset();
    node.store.reset();
    settle();
    std::erase_if(_adverts, [i](const auto& advert) { return advert.first.first == i; });
  }
  // Stopped, and its disk replaced by an empty one.
  void replace_disk(size_t i) {
    stop(i);
    _nodes.at(i)->disk = std::make_unique<dannan::test::sim::Disk>(world.random);
  }

  // Nothing passes between node `i` and any other until healed.
  void cut_off(size_t i) {
    for (size_t other = 0; other < _nodes.size(); ++other)
      if (other != i) _cut.insert({{i, other}, {other, i}});
  }
  void heal() { _cut.clear(); }
  // Node `i` runs a program from before the act: it does not know the message.
  void set_old(size_t i, bool old) { _nodes.at(i)->old = old; }
  // Node `i` is a member that does not serve the space, nor say it does: before it is started.
  void set_bystander(size_t i) { _nodes.at(i)->serves = false; }
  // Node `i` has left the agreed roster for good.
  void retire(size_t i) { _retired.insert(id(i)); }
  // Node `i` keeps a roster of its own: these and no others.
  void know(size_t i, std::set<dannan::identity::NodeId> members) { _known[i] = std::move(members); }
  // Only the next `count` requests of an act are delivered, as if the node running it stopped there;
  // none given, all are.
  void pass_founding(std::optional<size_t> count) { _founding_left = count; }
  // Of the requests of an act still to come, the one after the next `count` is lost, and no other.
  void lose_founding(size_t count) { _founding_lost = count; }
  size_t founding_requests() const { return _requests.size(); }
  // Every request of an act that node `to` was sent is delivered to it again.
  void redeliver_founding(size_t to) {
    for (const auto& [at, payload] : std::vector(_requests))
      if (at == to) founding(to).handle(payload, [](auto&&) {});
    pass(1000);
  }

  // The world's time goes on by `ms`, with everything that falls due in it.
  void pass(uint64_t ms) {
    bool there = false;
    world.after(ms, [&there] { there = true; });
    EXPECT_TRUE(world.run_until([&there] { return there; }, 1'000'000));
  }

  bool up(size_t i) const { return _nodes.at(i)->agreement != nullptr; }
  const dannan::identity::NodeId& id(size_t i) const { return _nodes.at(i)->id; }
  dannan::agree::Agreement& agreement(size_t i) { return *_nodes.at(i)->agreement; }
  agree::DurableStore& store(size_t i) { return *_nodes.at(i)->store; }
  agree::SpaceFounding& founding(size_t i) { return *_nodes.at(i)->founding; }
  std::vector<dannan::identity::NodeId> genesis() const { return _genesis.nodes; }
  std::vector<dannan::identity::NodeId> every_id() const {
    std::vector<dannan::identity::NodeId> out;
    for (const auto& node : _nodes) out.push_back(node->id);
    return out;
  }

  // Each call steps the world to its answer. A call that never answers fails the test by name.
  dannan::agree::Outcome found(size_t on) {
    return answer("found", [&](auto done) { agreement(on).found(space, patience, world.io.get_executor(), std::move(done)); });
  }
  dannan::agree::Outcome recover(size_t on) {
    return answer("recover", [&](auto done) { agreement(on).recover(space, patience, world.io.get_executor(), [](auto&&...) {}, std::move(done)); });
  }
  dannan::agree::Outcome transfer(size_t on, dannan::agree::Slot slot, std::vector<dannan::identity::NodeId> from, uint64_t from_version,
                                  std::vector<dannan::identity::NodeId> to, uint64_t to_version) {
    return answer("transfer", [&](auto done) {
      agreement(on).transfer(space, slot, std::move(from), from_version, std::move(to), to_version, patience, world.io.get_executor(), std::move(done));
    });
  }
  dannan::agree::Outcome write(size_t on, const std::string& name, const std::string& value, std::vector<dannan::identity::NodeId> replicas, uint64_t version) {
    const auto change = [value](std::span<const std::optional<dannan::agree::Bytes>> current) {
      dannan::agree::Changed out;
      out.values.assign(current.size(), dannan::agree::Bytes(value.begin(), value.end()));
      return out;
    };
    return answer("change", [&](auto done) {
      agreement(on).change(space, slot_of(name), {name_of(name)}, std::move(replicas), version, change, {}, patience, world.io.get_executor(), std::move(done));
    });
  }
  dannan::agree::Outcome read(size_t on, const std::string& name, std::vector<dannan::identity::NodeId> replicas, uint64_t version) {
    return answer("read", [&](auto done) {
      agreement(on).read(space, slot_of(name), {name_of(name)}, std::move(replicas), version, {}, patience, world.io.get_executor(), std::move(done));
    });
  }
  // The act of founding, run on node `on`, and its first step alone.
  agree::FoundingReport act(size_t on) {
    return answer<agree::FoundingReport>("the act", [&](auto done) { founding(on).found(space, patience, world.io.get_executor(), std::move(done)); });
  }
  agree::FoundingReport look(size_t on) {
    return answer<agree::FoundingReport>("the look", [&](auto done) { founding(on).look(space, patience, world.io.get_executor(), std::move(done)); });
  }
  // The one value an outcome carries; none for a name that holds nothing, or an outcome with none.
  static std::optional<std::string> value_of(const dannan::agree::Outcome& out) {
    if (out.values.empty() || !out.values.front()) return std::nullopt;
    return std::string(out.values.front()->begin(), out.values.front()->end());
  }
  static dannan::agree::Name name_of(const std::string& text) { return dannan::agree::Name(text.begin(), text.end()); }
  static dannan::agree::Slot slot_of(const std::string& name) { return dannan::agree::slot_of(name_of(name), slots); }

  // Past recovery_wait, with room to page and catch up after it.
  static constexpr std::chrono::milliseconds patience{60000};

  dannan::test::sim::World world;
  CryptoRoot crypto;
  std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();

 private:
  using Answer = std::function<void(std::optional<dannan::net::Bytes>, dannan::agree::Unanswered)>;
  struct Node {
    dannan::identity::NodeId id;
    std::unique_ptr<dannan::test::sim::Disk> disk;
    std::shared_ptr<agree::DurableStore> store;
    std::unique_ptr<dannan::agree::Agreement> agreement;
    std::unique_ptr<agree::SpaceFounding> founding;
    bool old = false;
    bool serves = true;
  };

  template <class Told = dannan::agree::Outcome, class Call>
  Told answer(const char* what, Call&& call) {
    auto out = std::make_shared<std::optional<Told>>();
    call([out](Told told) { *out = std::move(told); });
    EXPECT_TRUE(world.run_until([&] { return out->has_value(); }, 1'000'000)) << what << " never answered";
    return out->value_or(Told{});
  }
  void settle() {
    world.io.restart();
    world.io.poll();
  }
  size_t index(const dannan::identity::NodeId& id) const {
    return static_cast<size_t>(std::find_if(_nodes.begin(), _nodes.end(), [&id](const auto& node) { return node->id == id; }) - _nodes.begin());
  }

  // Told once: by the answer, or by the deadline.
  void send(size_t from, size_t to, dannan::net::MessageType type, dannan::net::Bytes payload, std::chrono::milliseconds deadline, Answer done) {
    auto told = std::make_shared<bool>(false);
    auto finish = [told, tell = std::move(done)](std::optional<dannan::net::Bytes> reply, dannan::agree::Unanswered why) {
      if (std::exchange(*told, true)) return;
      tell(std::move(reply), std::move(why));
    };
    world.after(static_cast<uint64_t>(deadline.count()), [finish] { finish(std::nullopt, "no answer within the deadline"); });
    if (to >= _nodes.size() || _cut.contains({from, to})) return;
    world.after(link_ms, [this, from, to, type, body = std::move(payload), finish] {
      if (!up(to)) return;
      const auto reply = [this, from, to, finish](dannan::net::Message message) {
        if (_cut.contains({to, from})) return;
        world.after(link_ms, [finish, back = std::move(message)] {
          if (const auto refusal = dannan::net::refusal_of(back)) return finish(std::nullopt, dannan::agree::Unanswered(refusal->message, false, true));
          finish(back.payload, {});
        });
      };
      if (type == agree::message::founding) {
        if (_nodes.at(to)->old) return finish(std::nullopt, dannan::agree::Unanswered("unrecognised", false, true));
        if (_founding_left && (*_founding_left)-- == 0) {
          _founding_left = 0;
          return;
        }
        if (_founding_lost && (*_founding_lost)-- == 0) return _founding_lost.reset();
        _requests.emplace_back(to, body);
        return founding(to).handle(body,
                                   [reply](dannan::net::Bytes back) { reply(dannan::net::Message{agree::message::founding_reply, std::move(back), {}}); });
      }
      if (auto now = agreement(to).serve_request(id(from), dannan::net::Message{type, body, {}}, reply)) reply(std::move(*now));
    });
  }

  static constexpr uint64_t link_ms = 5;
  dannan::test::sim::Time _time;
  dannan::agree::ReplicaSet _genesis;
  std::map<std::pair<size_t, std::string>, dannan::net::Bytes> _adverts;
  std::set<std::pair<size_t, size_t>> _cut;
  std::set<dannan::identity::NodeId> _retired;
  std::map<size_t, std::set<dannan::identity::NodeId>> _known;
  std::optional<size_t> _founding_left;
  std::optional<size_t> _founding_lost;
  std::vector<std::pair<size_t, dannan::net::Bytes>> _requests;
  std::vector<std::unique_ptr<Node>> _nodes;
};

}  // namespace dagda::test
