//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/head_checker.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <tuple>

#include "dagda/contract/stopping.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/register_map.h"
#include "dagda/heads/space.h"
#include "dagda/heads/tree.h"
#include "dagda/store/peer_call.h"
#include "dannan/identity/crypto.h"

namespace dagda::heads {
namespace {

using contract::RetentionClass;
using dannan::identity::NodeId;
using store::message::Validity;

// How often a space whose heads moved under the check is looked at again.
constexpr int looks = 3;

std::string directory_name(const SpaceId& id) { return space_directory({}, id).filename().string(); }

}  // namespace

class HeadChecker::Run {
 public:
  Run(const Services& services, const HeadCheckOptions& options, std::stop_token asked, std::stop_token stopping)
      : _services(services),
        _options(options),
        _asked(std::move(asked)),
        _stopping(std::move(stopping)),
        _on_asked(_asked, [this] { _calls.stop(); }),
        _on_stopping(_stopping, [this] { _calls.stop(); }) {}

  HeadCheckReport go() {
    try {
      pause();
      spaces();
      owner();
      _report.finished = true;
    } catch (const contract::MaintenanceStopping&) {
    }
    std::sort(_report.findings.begin(), _report.findings.end(),
              [](const auto& a, const auto& b) { return std::tie(a.space, a.head, a.object_class, a.id) < std::tie(b.space, b.head, b.object_class, b.id); });
    return std::move(_report);
  }

 private:
  using Key = std::pair<RetentionClass, ObjectId>;
  struct Answer {
    HeadObjectState state = HeadObjectState::unknown;
    std::optional<NodeId> holder;  // The member that has it; none when it is this node.
    std::set<NodeId> waiting;
  };
  // One head's part of the report, kept apart until the head is known to have stood throughout.
  struct Part {
    std::vector<HeadObjectFinding> findings;
    size_t objects = 0;
    bool cut_short = false;
  };

  // The tree nodes as the check reads them.
  class Nodes final : public TreeNodeStore {
   public:
    explicit Nodes(Run& run) : _run(run) {}
    ObjectId put(std::span<const uint8_t>) override { throw std::logic_error("the check of the heads writes nothing"); }
    std::optional<Bytes> get(const ObjectId& id) const override { return _run.node(id); }

   private:
    Run& _run;
  };

  void pause() const {
    if (_asked.stop_requested() || _stopping.stop_requested()) throw contract::MaintenanceStopping();
  }

  std::set<NodeId> others() const {
    auto out = _services.context.nodes().members();
    for (const auto& record : _services.context.nodes().active()) out.insert(record.id);
    out.erase(_services.context.identity().id());
    return out;
  }

  // What one member says of `ids`; nothing when it gives no answer that can be read.
  std::optional<std::vector<Validity>> ask(const dannan::membership::NodeRecord& peer, RetentionClass object_class, const std::vector<ObjectId>& ids) {
    const auto outcome = store::call_and_wait(_services.context, _calls, peer, store::message::check_objects, store::message::encode_check({object_class, ids}),
                                              dannan::sched::FrameType::speculative, _options.call);
    pause();
    if (!outcome.reply) {
      // One that is silent costs this run a single call.
      _silent.insert(peer.id);
      return std::nullopt;
    }
    if (outcome.reply->type != store::message::check_objects_reply) return std::nullopt;
    try {
      return store::message::decode_validity(outcome.reply->payload, ids.size());
    } catch (const dannan::net::DecodeError&) {
      return std::nullopt;
    }
  }

  std::map<ObjectId, Answer> ask_once(RetentionClass object_class, const std::vector<ObjectId>& ids) {
    std::map<ObjectId, Answer> out;
    auto left = ids;
    const auto take = [&](const NodeId& member, bool self, const std::optional<std::vector<Validity>>& said) {
      std::vector<ObjectId> still;
      for (size_t i = 0; i < left.size(); ++i) {
        auto& answer = out[left[i]];
        const auto one = said ? (*said)[i] : Validity::cannot_say;
        if (one == Validity::intact) {
          answer = Answer{HeadObjectState::held, self ? std::nullopt : std::optional(member), {}};
          continue;
        }
        if (one == Validity::cannot_say) answer.waiting.insert(member);
        still.push_back(left[i]);
      }
      left = std::move(still);
    };
    take(_services.context.identity().id(), true, _services.here(object_class, left));
    std::set<NodeId> asked;
    // One that joins while the others are asked is asked too.
    for (bool more = true; more && !left.empty();) {
      more = false;
      const auto active = _services.context.nodes().active();
      for (const auto& member : others()) {
        if (left.empty()) break;
        if (!asked.insert(member).second) continue;
        more = true;
        pause();
        const auto peer = std::find_if(active.begin(), active.end(), [&](const auto& record) { return record.id == member; });
        take(member, false, peer == active.end() || _silent.contains(member) ? std::nullopt : ask(*peer, object_class, left));
      }
    }
    for (const auto& id : left) out[id].state = out[id].waiting.empty() ? HeadObjectState::nobody : HeadObjectState::unknown;
    return out;
  }

  // Asks of those not answered for yet, at most max_valid_batch of them.
  void learn(RetentionClass object_class, const std::vector<ObjectId>& ids) {
    if (ids.empty()) return;
    auto said = ask_once(object_class, ids);
    // A copy on its way from one member to another can be missed at both: nobody is said only twice over.
    std::vector<ObjectId> again;
    for (const auto& [id, answer] : said)
      if (answer.state == HeadObjectState::nobody) again.push_back(id);
    if (!again.empty())
      for (auto& [id, answer] : ask_once(object_class, again)) said[id] = std::move(answer);
    for (auto& [id, answer] : said) _answers[{object_class, id}] = std::move(answer);
  }

  std::optional<Bytes> node(const ObjectId& id) {
    pause();
    try {
      if (auto bytes = _services.control.look(id)) return bytes;
    } catch (const std::exception&) {
      // Not to be read here: another member may have it.
    }
    const Key key{RetentionClass::control, id};
    if (!_answers.contains(key)) learn(RetentionClass::control, {id});
    const auto& holder = _answers.at(key).holder;
    if (!holder) return std::nullopt;
    for (const auto& peer : _services.context.nodes().active()) {
      if (peer.id != *holder) continue;
      const auto outcome = store::call_and_wait(_services.context, _calls, peer, store::message::get_control_object, store::message::encode_id(id),
                                                dannan::sched::FrameType::speculative, _options.call);
      pause();
      if (!outcome.reply || outcome.reply->type != store::message::control_object_reply) return std::nullopt;
      try {
        auto object = store::message::decode_control_object(outcome.reply->payload);
        if (object.id == id && store::object_id(object.data) == id) return std::move(object.data);
      } catch (const dannan::net::DecodeError&) {
      }
      return std::nullopt;
    }
    return std::nullopt;
  }

  // Asks of every object in `named` (whether it is a tree node) and adds what is not held to `part`.
  void judge(const std::map<Key, bool>& named, const HeadObjectFinding& of, Part& part) {
    for (const auto object_class : {RetentionClass::data, RetentionClass::control}) {
      std::vector<ObjectId> batch;
      for (const auto& [key, tree_node] : named) {
        if (key.first != object_class || _answers.contains(key)) continue;
        batch.push_back(key.second);
        if (batch.size() < store::message::max_valid_batch) continue;
        pause();
        learn(object_class, batch);
        batch.clear();
      }
      pause();
      learn(object_class, batch);
    }
    part.objects += named.size();
    for (const auto& [key, tree_node] : named) {
      const auto& answer = _answers.at(key);
      if (answer.state == HeadObjectState::held) continue;
      auto finding = of;
      finding.object_class = key.first;
      finding.id = key.second;
      finding.state = answer.state;
      finding.tree_node = tree_node;
      finding.waiting.assign(answer.waiting.begin(), answer.waiting.end());
      part.findings.push_back(std::move(finding));
    }
  }

  Part head(const Space& space, const SpaceId& id, const Record& record) {
    Part part;
    // Genesis names nothing.
    if (record.generation < 2) return part;
    const SpaceView view{record.generation, 0, record.hash, space.spec().codec->decode_full(record.payload), {}};
    const auto fields = space.fields(view);
    std::map<Key, bool> named;
    for (const auto& object : fields.named_data) named.try_emplace({RetentionClass::data, object}, false);
    for (const auto& object : fields.named_control) named.try_emplace({RetentionClass::control, object}, false);
    if (space.spec().tree && fields.root) {
      const Nodes nodes(*this);
      std::vector<ObjectId> left{*fields.root};
      std::set<ObjectId> seen;
      while (!left.empty()) {
        const auto at = left.back();
        left.pop_back();
        if (!seen.insert(at).second) continue;
        named[{RetentionClass::control, at}] = true;
        const auto bytes = nodes.get(at);
        if (!bytes) {
          part.cut_short = true;
          continue;
        }
        try {
          for (const auto& child : space.spec().tree->node_children(*bytes)) {
            if (child.data)
              named.try_emplace({RetentionClass::data, child.id}, false);
            else if (child.named)
              named.try_emplace({RetentionClass::control, child.id}, false);
            else
              left.push_back(child.id);
          }
        } catch (const std::exception&) {
          part.cut_short = true;
        }
      }
      if (const auto map = _services.registers.find(id); map && !part.cut_short)
        for (const auto& object : map->named_objects(view, nodes, [this] { pause(); })) named.try_emplace({RetentionClass::data, object}, false);
    }
    HeadObjectFinding of;
    of.space = space.spec().name;
    of.head = record.hash;
    judge(named, of, part);
    return part;
  }

  void not_checked(std::string space, std::string why) { _report.not_checked.push_back({std::move(space), std::move(why)}); }

  void check(Space& space, const SpaceId& id) {
    const auto& name = space.spec().name;
    if (space.replica().recovery_required()) return not_checked(name, "this node has lost the space's heads and not yet had them back");
    for (int look = 0; look < looks; ++look) {
      _answers.clear();
      const auto standing = space.usable_head_identities();
      std::map<Hash256, Part> parts;
      std::string failed;
      try {
        for (const auto& record : space.usable_heads()) parts.emplace(record.hash, head(space, id, record));
      } catch (const contract::MaintenanceStopping&) {
        throw;
      } catch (const std::exception& error) {
        failed = std::string("a head could not be read: ") + error.what();
      }
      std::set<Hash256> now;
      for (const auto& one : space.usable_head_identities()) now.insert(one.hash);
      // What only a replaced head named may have been freed since, rightly. One replaced that lacked nothing is
      // reported as it was found, so a space that is always being written to is checked too.
      bool doubtful = false;
      for (const auto& [hash, part] : parts) doubtful = doubtful || (!now.contains(hash) && (part.cut_short || !part.findings.empty()));
      for (const auto& one : standing) {
        const bool still = now.contains(one.hash);
        if (!parts.contains(one.hash) && still && failed.empty()) failed = "a head could not be read";
        if (!parts.contains(one.hash) && !still) doubtful = true;
      }
      if (doubtful) continue;
      if (!failed.empty()) return not_checked(name, failed);
      ++_report.spaces;
      _report.heads += parts.size();
      for (auto& [hash, part] : parts) add(std::move(part));
      return;
    }
    not_checked(name, "its heads kept changing while they were checked");
  }

  void add(Part part) {
    _report.objects += part.objects;
    if (part.cut_short) ++_report.heads_cut_short;
    std::move(part.findings.begin(), part.findings.end(), std::back_inserter(_report.findings));
  }

  void spaces() {
    if (_services.spaces)
      for (const auto* exchange : _services.spaces->exchanges()) {
        pause();
        const auto id = exchange->space_id();
        if (auto* space = _services.spaces->find(id)) check(*space, id);
      }
    std::set<std::string> kept;
    try {
      kept = space_directories(_services.state);
    } catch (const std::filesystem::filesystem_error& error) {
      return not_checked("the head spaces on this node's disk", std::string("they could not be listed: ") + error.what());
    }
    for (const auto& directory : kept)
      if (!open(directory)) not_checked(directory, "the space is on this node's disk and is not open");
  }

  // A node-local space that is open names no object the members hold, so it is passed over.
  bool open(const std::string& directory) const {
    if (!_services.spaces) return false;
    try {
      const auto bytes = dannan::identity::unhex(directory);
      SpaceId id;
      if (!bytes || bytes->size() != id.bytes.size()) return false;
      std::copy(bytes->begin(), bytes->end(), id.bytes.begin());
      return directory_name(id) == directory && _services.spaces->find(id);
    } catch (const std::exception&) {
      return false;
    }
  }

  void owner() {
    pause();
    auto owner = _services.owner([this] { pause(); });
    for (int look = 0; look < looks; ++look) {
      if (!owner) return;
      if (!owner->why.empty()) return not_checked(owner->domain, owner->why);
      _answers.clear();
      std::map<Key, bool> named;
      for (const auto& id : owner->state.data) named.try_emplace({RetentionClass::data, id}, false);
      for (const auto& id : owner->state.control) named.try_emplace({RetentionClass::control, id}, false);
      HeadObjectFinding of;
      of.space = owner->domain;
      of.owner_generation = owner->state.generation;
      Part part;
      judge(named, of, part);
      // As with a space's heads: a finding stands only if the state it is of still does.
      auto now = part.findings.empty() ? std::nullopt : _services.owner([this] { pause(); });
      if (part.findings.empty() || (now && now->why.empty() && now->state.generation == owner->state.generation)) {
        add(std::move(part));
        ++_report.spaces;
        return;
      }
      owner = std::move(now);
    }
    if (owner) not_checked(owner->domain, "its state kept changing while it was checked");
  }

  const Services& _services;
  const HeadCheckOptions _options;
  const std::stop_token _asked;
  const std::stop_token _stopping;
  contract::InFlightCalls _calls{"the check of the heads is ending"};
  // After the calls they stop.
  const std::stop_callback<std::function<void()>> _on_asked;
  const std::stop_callback<std::function<void()>> _on_stopping;
  HeadCheckReport _report;
  std::map<Key, Answer> _answers;  // Of the space, or the owner, being checked.
  std::set<NodeId> _silent;
};

HeadChecker::HeadChecker(Services services) : _services(std::move(services)) {}

HeadCheckReport HeadChecker::run(const HeadCheckOptions& options, std::stop_token stop) {
  if (options.call <= std::chrono::milliseconds::zero()) throw std::invalid_argument("the check of the heads needs a call time above zero");
  return Run(_services, options, std::move(stop), _stopping.get_token()).go();
}

}  // namespace dagda::heads
