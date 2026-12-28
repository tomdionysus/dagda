//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/agree/space_founding.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <limits>
#include <map>
#include <utility>

#include "dannan/contract/thread_safety.h"
#include "dannan/net/codec.h"

namespace dagda::agree {

using dannan::identity::NodeId;
using dannan::net::Bytes;
using Token = DurableStore::Token;

void message::register_founding_types(dannan::Routes& routes) {
  using dannan::net::Frames;
  using dannan::net::Lanes;
  routes.add({"dagda/founding", Lanes::control, Frames::any});
  routes.add({"dagda/founding_reply", Lanes::control, Frames::any});
}

namespace {

constexpr uint8_t version = 1;
constexpr size_t max_space = 1024;
constexpr size_t max_why = 1024;
constexpr size_t max_bound = 64;
constexpr size_t max_roster = 65536;

enum class Step : uint8_t { ask = 0, bind = 1, open = 2, agree = 3 };

struct Request {
  Step step = Step::ask;
  Token act{};
  Token opening{};      // Bind only: the opening the member told.
  uint32_t within = 0;  // Agree only: the milliseconds the member has for it.
  std::string space;
};

struct Reply {
  bool serving = false;
  bool votes = false;
  DurableStore::Founding store;
  // Who the member counts as members: each node keeps its own roster.
  std::vector<NodeId> roster;
  // Agree only: whether the space's table is agreed, and why not.
  bool agreed = false;
  std::string why;
};

Bytes encode(const Request& request) {
  dannan::net::Writer out;
  out.u8(version);
  out.u8(static_cast<uint8_t>(request.step));
  out.raw(request.act);
  out.raw(request.opening);
  out.u32(request.within);
  out.string(request.space);
  return out.take();
}

Request decode_request(std::span<const uint8_t> bytes) {
  dannan::net::Reader in(bytes);
  if (const auto got = in.u8(); got != version) throw dannan::net::DecodeError("a founding request of version " + std::to_string(got));
  Request out;
  const auto step = in.u8();
  if (step > static_cast<uint8_t>(Step::agree)) throw dannan::net::DecodeError("a founding request with an unknown step");
  out.step = static_cast<Step>(step);
  out.act = in.fixed<16>();
  out.opening = in.fixed<16>();
  out.within = in.u32();
  out.space = in.string(max_space);
  in.finish();
  return out;
}

Bytes encode(const Reply& reply) {
  dannan::net::Writer out;
  out.u8(version);
  out.u8(reply.serving ? 1 : 0);
  out.u8(static_cast<uint8_t>((reply.store.kept ? 1 : 0) | (reply.store.failed ? 2 : 0) | (reply.store.done ? 4 : 0) | (reply.votes ? 8 : 0) |
                              (reply.agreed ? 16 : 0)));
  out.raw(reply.store.opening);
  out.u8(reply.store.opened ? 1 : 0);
  out.raw(reply.store.opened.value_or(Token{}));
  out.u32(static_cast<uint32_t>(reply.store.bound.size()));
  for (const auto& act : reply.store.bound) out.raw(act);
  out.u32(static_cast<uint32_t>(reply.roster.size()));
  for (const auto& id : reply.roster) out.raw(id.bytes);
  out.string(reply.why.substr(0, max_why));
  return out.take();
}

Reply decode_reply(std::span<const uint8_t> bytes) {
  dannan::net::Reader in(bytes);
  if (const auto got = in.u8(); got != version) throw dannan::net::DecodeError("a founding reply of version " + std::to_string(got));
  Reply out;
  out.serving = in.u8() != 0;
  const auto flags = in.u8();
  out.store.kept = (flags & 1) != 0;
  out.store.failed = (flags & 2) != 0;
  out.store.done = (flags & 4) != 0;
  out.votes = (flags & 8) != 0;
  out.agreed = (flags & 16) != 0;
  out.store.opening = in.fixed<16>();
  const bool opened = in.u8() != 0;
  const auto by = in.fixed<16>();
  if (opened) out.store.opened = by;
  const auto bound = in.u32();
  if (bound > max_bound) throw dannan::net::DecodeError("a founding reply bound to too many acts");
  for (uint32_t i = 0; i < bound; ++i) out.store.bound.push_back(in.fixed<16>());
  const auto members = in.u32();
  if (members > max_roster) throw dannan::net::DecodeError("a founding reply with too long a roster");
  for (uint32_t i = 0; i < members; ++i) out.roster.push_back(NodeId{in.fixed<16>()});
  out.why = in.string(max_why);
  in.finish();
  return out;
}

// A peer's answer read, or why there is none.
std::optional<Reply> read_reply(const std::optional<Bytes>& payload, std::string& why) {
  if (!payload) return std::nullopt;
  try {
    return decode_reply(*payload);
  } catch (const std::exception& error) {
    why = std::string("its answer cannot be read: ") + error.what();
    return std::nullopt;
  }
}

// What one member said last, and how the report has it.
struct Heard {
  FoundingMember member;
  std::optional<Reply> reply;
};

using State = FoundingMember::State;
using Result = FoundingReport::Result;

void take(Heard& heard, Reply reply) {
  auto& member = heard.member;
  member.votes = reply.serving && reply.votes;
  if (!reply.serving) {
    member.state = State::not_serving;
    member.why = "it does not serve the space";
  } else if (reply.store.failed) {
    member.state = State::failed;
    member.why = "its store stopped on a fault";
  } else if (reply.store.opened) {
    member.state = State::opened;
    member.why = "its store was opened by an act of founding";
  } else if (reply.store.kept) {
    member.state = State::kept;
    member.why = reply.votes ? "its store has kept something, and votes" : "its store has kept something, and does not vote";
  } else if (!reply.store.bound.empty()) {
    member.state = State::bound;
    member.why = "its store is bound to an act of founding, and not opened";
  } else {
    member.state = State::empty;
    member.why = "its store has kept nothing";
  }
  heard.reply = std::move(reply);
}

void silence(Heard& heard, std::string why) {
  heard.member.state = State::silent;
  heard.member.votes = false;
  heard.member.why = why.empty() ? "no answer" : std::move(why);
  heard.reply.reset();
}

std::string named(const std::vector<const Heard*>& holding) {
  std::string out;
  for (const auto* heard : holding) out += (out.empty() ? "" : "; ") + dannan::identity::to_string(heard->member.node) + ": " + heard->member.why;
  return out;
}

bool has(const std::vector<Token>& acts, const Token& act) { return std::find(acts.begin(), acts.end(), act) != acts.end(); }

}  // namespace

// Every step runs with _mutex held, posted to the executor: an answer given inside a call is not taken
// inside it, and once stop() returns nothing here reaches the ports again.
class SpaceFounding::Core : public std::enable_shared_from_this<Core> {
 public:
  Core(Parts parts, SpaceFoundingOptions options) : _parts(std::move(parts)), _options(options) {}

  void stop() DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    _stopped = true;
    _spaces.clear();
    for (const auto& act : std::exchange(_acts, {})) finish(act, Result::held, "this node is stopping");
  }

  void serve(std::string space, std::shared_ptr<DurableStore> store) DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    const auto serial = ++_serial;
    _spaces.insert_or_assign(space, Served{std::move(store), serial, {}, std::nullopt});
    look_later(std::move(space), serial);
  }
  void unserve(const std::string& space) DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    _spaces.erase(space);
  }

  void handle(std::span<const uint8_t> request, std::function<void(Bytes)> reply) DANNAN_EXCLUDES(_mutex) {
    auto asked = decode_request(request);
    dannan::contract::Lock lock(_mutex);
    if (_stopped) return;
    answer(asked, [reply = std::move(reply)](Reply told) { reply(encode(told)); });
  }

  void begin(std::string space, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(FoundingReport)> done,
             bool look_only) DANNAN_EXCLUDES(_mutex) {
    auto act = std::make_shared<Act>();
    act->space = std::move(space);
    act->until = _parts.now() + deadline;
    act->executor = std::move(executor);
    act->done = std::move(done);
    act->look_only = look_only;
    dannan::contract::Lock lock(_mutex);
    if (_stopped) return finish(act, Result::held, "this node is stopping");
    start(act);
  }

  std::optional<SpaceState> state(const std::string& space) const DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    const auto found = _spaces.find(space);
    if (found == _spaces.end()) return std::nullopt;
    return state_of(found->second);
  }

  std::map<std::string, SpaceState> states() const DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    std::map<std::string, SpaceState> out;
    for (const auto& [space, served] : _spaces) out.emplace(space, state_of(served));
    return out;
  }

 private:
  struct Served {
    std::shared_ptr<DurableStore> store;
    // Told apart from an earlier serve() of the same name.
    uint64_t serial = 0;
    // What each member said when all were last asked.
    std::map<NodeId, FoundingMember> seen;
    std::optional<SpaceState> logged;
  };
  struct Act {
    Token id{};
    std::string space;
    dannan::contract::TimePoint until;
    boost::asio::any_io_executor executor;
    std::function<void(FoundingReport)> done;
    bool look_only = false;
    bool finished = false;
    std::string stage = "the members were being asked";
    std::map<NodeId, Heard> members;
    // Answers still to come in this stage.
    size_t waiting = 0;
    // Those told to open.
    std::set<NodeId> opening;
    // Those asked to agree the space's table.
    std::set<NodeId> agreeing;
  };
  using ActPtr = std::shared_ptr<Act>;

  // Posts `task` to run with the lock held, unless this has stopped by then.
  void run(std::function<void(Core&)> task) const {
    boost::asio::post(_parts.executor, [weak = weak_from_this(), task = std::move(task)] {
      const auto self = std::const_pointer_cast<Core>(weak.lock());
      if (!self) return;
      dannan::contract::Lock lock(self->_mutex);
      if (!self->_stopped) task(*self);
    });
  }
  // As run(), for an act that is still under way.
  void go_on(const ActPtr& act, std::function<void(Core&)> task) const {
    run([act, task = std::move(task)](Core& core) {
      if (!act->finished) task(core);
    });
  }

  // What is left of an act's time.
  std::chrono::milliseconds left(const ActPtr& act) const {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(act->until - _parts.now()));
  }

  // This node's own part of an act: what its store proves, and does.
  void answer(const Request& request, std::function<void(Reply)> told) DANNAN_REQUIRES(_mutex) {
    const auto roster = _parts.members();
    Reply reply;
    reply.roster.assign(roster.begin(), roster.end());
    const auto found = _spaces.find(request.space);
    if (found == _spaces.end()) return told(std::move(reply));
    reply.serving = true;
    const auto store = found->second.store;
    // The store is held weakly: its last work may outlive it, and must not keep it.
    auto then = [weak = std::weak_ptr<DurableStore>(store), reply, told](DurableStore::Founding founding) mutable {
      const auto held = weak.lock();
      reply.votes = held && held->ready();
      reply.store = std::move(founding);
      told(std::move(reply));
    };
    switch (request.step) {
      case Step::ask:
        return store->founding(std::move(then));
      case Step::bind:
        return store->bind(request.act, request.opening, std::move(then));
      case Step::open:
        return store->open_for(request.act, std::move(then));
      case Step::agree:
        if (!store->ready()) {
          reply.why = "its store does not vote";
          return told(std::move(reply));
        }
        reply.votes = true;
        return _parts.agree(request.space, std::chrono::milliseconds(request.within),
                            [reply = std::move(reply), told = std::move(told)](dannan::agree::Outcome outcome) mutable {
                              reply.agreed = outcome.committed;
                              reply.why = std::move(outcome.why);
                              told(std::move(reply));
                            });
    }
  }

  void send(const ActPtr& act, const NodeId& to, Step step, const Token& token, const Token& opening, void (Core::*next)(const ActPtr&))
      DANNAN_REQUIRES(_mutex) {
    ++act->waiting;
    const Request request{step, token, opening, 0, act->space};
    if (to == _parts.self)
      return answer(request, [weak = weak_from_this(), act, to, next](Reply reply) {
        if (const auto self = weak.lock())
          self->go_on(act, [act, to, next, reply = std::move(reply)](Core& core) DANNAN_REQUIRES(core._mutex) { core.arrived(act, to, reply, {}, next); });
      });
    _parts.call(to, message::founding, encode(request), std::min(_options.ask, left(act)),
                [weak = weak_from_this(), act, to, next](std::optional<Bytes> payload, std::string why) {
                  const auto self = weak.lock();
                  if (!self) return;
                  auto reply = read_reply(payload, why);
                  self->go_on(act, [act, to, next, reply = std::move(reply), why = std::move(why)](Core& core)
                                       DANNAN_REQUIRES(core._mutex) { core.arrived(act, to, reply, why, next); });
                });
  }
  void arrived(const ActPtr& act, const NodeId& from, std::optional<Reply> reply, std::string why, void (Core::*next)(const ActPtr&)) DANNAN_REQUIRES(_mutex) {
    auto& heard = act->members.at(from);
    if (reply)
      take(heard, std::move(*reply));
    else
      silence(heard, std::move(why));
    if (--act->waiting == 0) (this->*next)(act);
  }

  // Ask: every member of the agreed roster, and every first node that has left it named.
  void start(const ActPtr& act) DANNAN_REQUIRES(_mutex) {
    _parts.entropy.fill(act->id);
    _acts.insert(act);
    const auto roster = _parts.members();
    for (const auto& id : roster) act->members[id].member = {id, State::silent, false, "it has not answered yet"};
    for (const auto& id : _parts.genesis)
      if (!roster.contains(id)) act->members[id].member = {id, State::retired, false, "it has left the roster"};
    if (!roster.contains(_parts.self)) return finish(act, Result::held, "this node is not in the agreed roster it knows");
    _parts.after(left(act), [weak = weak_from_this(), act] {
      if (const auto self = weak.lock())
        self->go_on(act, [act](Core& core) DANNAN_REQUIRES(core._mutex) { core.finish(act, Result::held, "the deadline passed while " + act->stage); });
    });
    for (const auto& id : roster) send(act, id, Step::ask, act->id, {}, &Core::asked);
  }

  // Who could remember what the others have forgotten decides what may be done.
  void asked(const ActPtr& act) DANNAN_REQUIRES(_mutex) {
    remember(act);
    std::vector<const Heard*> silent, kept, unopened, not_serving;
    std::vector<Token> acts;
    bool votes_kept = false;
    size_t genesis = 0;
    std::string unknown;
    for (auto& [id, heard] : act->members) {
      const bool first = std::find(_parts.genesis.begin(), _parts.genesis.end(), id) != _parts.genesis.end();
      if (first && heard.member.state != State::retired) ++genesis;
      if (heard.member.state == State::silent || heard.member.state == State::failed) silent.push_back(&heard);
      if (first && heard.member.state == State::not_serving) not_serving.push_back(&heard);
      if (heard.member.state == State::kept) {
        kept.push_back(&heard);
        votes_kept |= heard.member.votes;
      }
      if (heard.member.state == State::opened && !has(acts, *heard.reply->store.opened)) acts.push_back(*heard.reply->store.opened);
      if (heard.member.state == State::bound || heard.member.state == State::empty) unopened.push_back(&heard);
      if (!heard.reply) continue;
      // Each node keeps its own roster: one the others count, that this node does not, may remember.
      for (const auto& other : heard.reply->roster) {
        const auto known = act->members.find(other);
        if (known == act->members.end() || known->second.member.state == State::retired)
          unknown = dannan::identity::to_string(id) + " counts " + dannan::identity::to_string(other) +
                    " as a member, and this node does not: run this where it is known, or retire it on every node";
      }
    }
    if (!silent.empty()) return finish(act, Result::held, "every member must answer. " + named(silent));
    if (!unknown.empty()) return finish(act, Result::held, unknown);

    if (!acts.empty()) {
      // Something was opened, so every store was bound before it: the rest are finished, but for one
      // that has lost its disk since, which recovers.
      std::vector<std::pair<NodeId, Token>> open;
      for (const auto* heard : unopened) {
        const auto& bound = heard->reply->store.bound;
        const auto by = std::find_if(bound.begin(), bound.end(), [&acts](const Token& one) { return has(acts, one); });
        if (by != bound.end()) open.emplace_back(heard->member.node, *by);
      }
      if (act->look_only)
        return finish(act, open.empty() ? Result::already : Result::held, open.empty() ? "" : "an act was interrupted: found the space again");
      if (open.empty()) return agree(act, Result::already);
      act->stage = "the stores were being opened";
      for (const auto& [id, token] : open) act->opening.insert(id);
      for (const auto& [id, token] : open) send(act, id, Step::open, token, {}, &Core::opened);
      return;
    }
    if (votes_kept) return finish(act, Result::already, {});
    if (!kept.empty()) return finish(act, Result::held, "the space has voted, and is recovered or restored, not founded. " + named(kept));
    if (!not_serving.empty()) return finish(act, Result::held, "every first node of the space must serve it. " + named(not_serving));
    // Fewer could not agree on the space's table; and a node that has lost its roster knows only itself.
    if (genesis * 2 <= _parts.genesis.size()) return finish(act, Result::held, "no majority of the space's first nodes is in the roster this node knows");
    if (act->look_only) return finish(act, Result::held, "the space waits to be founded");

    act->stage = "the stores were being bound";
    for (const auto* heard : unopened) send(act, heard->member.node, Step::bind, act->id, heard->reply->store.opening, &Core::bound);
  }

  void bound(const ActPtr& act) DANNAN_REQUIRES(_mutex) {
    if (const auto holding = without(act, [&act](const Heard& heard) { return has(heard.reply->store.bound, act->id) && heard.member.state == State::bound; });
        !holding.empty())
      return finish(act, Result::held, "not every store could be bound. " + named(holding));
    act->stage = "the promises given before it were running out";
    _parts.after(_options.settle, [weak = weak_from_this(), act] {
      if (const auto self = weak.lock()) self->go_on(act, [act](Core& core) DANNAN_REQUIRES(core._mutex) { core.settled(act); });
    });
  }

  void settled(const ActPtr& act) DANNAN_REQUIRES(_mutex) {
    act->stage = "the stores were being opened";
    for (const auto& [id, heard] : act->members)
      if (heard.member.state == State::bound) act->opening.insert(id);
    for (const auto& id : act->opening) send(act, id, Step::open, act->id, {}, &Core::opened);
  }

  // By this act or another at the same time: both were whole when they opened anything.
  void opened(const ActPtr& act) DANNAN_REQUIRES(_mutex) {
    const auto holding = without(act, [&act](const Heard& heard) { return !act->opening.contains(heard.member.node) || heard.member.state == State::opened; });
    if (!holding.empty()) return finish(act, Result::held, "not every store could be opened. " + named(holding));
    agree(act, Result::founded);
  }

  // The members that serve the space and do not pass, and those with no answer.
  template <class Passes>
  std::vector<const Heard*> without(const ActPtr& act, Passes passes) const DANNAN_REQUIRES(_mutex) {
    std::vector<const Heard*> out;
    for (const auto& [id, heard] : act->members) {
      if (heard.member.state == State::retired || heard.member.state == State::not_serving) continue;
      if (!heard.reply || heard.member.state == State::failed || !passes(heard)) out.push_back(&heard);
    }
    return out;
  }

  // Only a node that serves the space may propose in it: any other asks the members that vote.
  void agree(const ActPtr& act, Result result) DANNAN_REQUIRES(_mutex) {
    act->stage = "the space's table was being agreed";
    if (!_spaces.contains(act->space)) return agree_through(act, result, "no member that answered votes");
    _parts.agree(act->space, left(act), [weak = weak_from_this(), act, result](dannan::agree::Outcome outcome) {
      if (const auto self = weak.lock())
        self->go_on(act, [act, result, outcome = std::move(outcome)](Core& core)
                             DANNAN_REQUIRES(core._mutex) { core.agreed(act, result, outcome.committed, outcome.why); });
    });
  }
  void agreed(const ActPtr& act, Result result, bool committed, const std::string& why) DANNAN_REQUIRES(_mutex) {
    if (!committed) return finish(act, Result::held, "the space's table is not agreed yet, so run this again: " + why);
    finish(act, result, {});
  }
  // One member after another, each with its share of the time left, so that one that has stopped
  // leaves time to ask the next. What each showed of its store stands in the report whatever it answers.
  void agree_through(const ActPtr& act, Result result, std::string why) DANNAN_REQUIRES(_mutex) {
    std::vector<NodeId> untried;
    for (const auto& [id, heard] : act->members)
      if (heard.member.votes && !act->agreeing.contains(id)) untried.push_back(id);
    if (untried.empty()) return agreed(act, result, false, why);
    const auto to = untried.front();
    act->agreeing.insert(to);
    const auto within = std::max(std::chrono::milliseconds(1), left(act) / static_cast<int64_t>(untried.size()));
    const auto told_within = static_cast<uint32_t>(std::min<int64_t>(within.count(), std::numeric_limits<uint32_t>::max()));
    _parts.call(to, message::founding, encode(Request{Step::agree, act->id, {}, told_within, act->space}), within,
                [weak = weak_from_this(), act, result, to](std::optional<Bytes> payload, std::string failure) {
                  const auto self = weak.lock();
                  if (!self) return;
                  const auto reply = read_reply(payload, failure);
                  const bool committed = reply && reply->agreed;
                  auto said = dannan::identity::to_string(to) + ": " + (reply ? reply->why : failure);
                  self->go_on(act, [act, result, committed, said = std::move(said)](Core& core) DANNAN_REQUIRES(core._mutex) {
                    if (committed) return core.agreed(act, result, true, {});
                    core.agree_through(act, result, said);
                  });
                });
  }

  void finish(const ActPtr& act, Result result, std::string why) DANNAN_REQUIRES(_mutex) {
    act->finished = true;
    _acts.erase(act);
    FoundingReport report;
    report.result = result;
    report.why = std::move(why);
    for (const auto& [id, heard] : act->members) report.members.push_back(heard.member);
    if (!act->look_only) {
      if (result == Result::founded) _parts.logger.info("space " + act->space + " is founded");
      if (result == Result::held) _parts.logger.warn("space " + act->space + " is not founded: " + report.why);
      remember(act);
    }
    boost::asio::post(act->executor, [done = std::move(act->done), report = std::move(report)]() mutable { done(std::move(report)); });
  }

  void remember(const ActPtr& act) DANNAN_REQUIRES(_mutex) {
    const auto found = _spaces.find(act->space);
    if (found == _spaces.end()) return;
    found->second.seen.clear();
    for (const auto& [id, heard] : act->members) found->second.seen.emplace(id, heard.member);
    say(act->space, found->second);
  }

  static SpaceState state_of(const Served& served) {
    if (served.store->ready()) return SpaceState::working;
    size_t members = 0, answered = 0;
    for (const auto& [id, member] : served.seen) {
      if (member.state == State::kept || member.state == State::opened) return SpaceState::recovering;
      if (member.state == State::retired) continue;
      ++members;
      if (member.state != State::silent) ++answered;
    }
    return answered * 2 > members ? SpaceState::unfounded : SpaceState::unknown;
  }

  // Each change once.
  void say(const std::string& space, Served& served) DANNAN_REQUIRES(_mutex) {
    const auto now = state_of(served);
    if (served.logged == now) return;
    served.logged = now;
    const auto line = "space " + space + (now == SpaceState::working ? " works on this node" : " does not work on this node: " + space_state_why(now));
    if (now == SpaceState::unfounded || now == SpaceState::unknown) return _parts.logger.warn(line);
    _parts.logger.info(line);
  }

  void look_later(std::string space, uint64_t serial) DANNAN_REQUIRES(_mutex) {
    _parts.after(_options.look_every, [weak = weak_from_this(), space = std::move(space), serial] {
      if (const auto self = weak.lock()) self->run([space, serial](Core& core) DANNAN_REQUIRES(core._mutex) { core.look_now(space, serial); });
    });
  }
  void look_now(const std::string& space, uint64_t serial) DANNAN_REQUIRES(_mutex) {
    const auto found = _spaces.find(space);
    if (found == _spaces.end() || found->second.serial != serial) return;
    if (found->second.store->ready()) {
      say(space, found->second);
    } else {
      auto act = std::make_shared<Act>();
      act->space = space;
      act->until = _parts.now() + _options.ask;
      act->executor = _parts.executor;
      act->done = [](auto&&) {};
      act->look_only = true;
      start(act);
    }
    look_later(space, serial);
  }

  const Parts _parts;
  const SpaceFoundingOptions _options;
  mutable dannan::contract::Mutex _mutex;
  bool _stopped DANNAN_GUARDED_BY(_mutex) = false;
  uint64_t _serial DANNAN_GUARDED_BY(_mutex) = 0;
  std::map<std::string, Served> _spaces DANNAN_GUARDED_BY(_mutex);
  std::set<ActPtr> _acts DANNAN_GUARDED_BY(_mutex);
};

const char* space_state_name(SpaceState state) noexcept {
  switch (state) {
    case SpaceState::working:
      return "working";
    case SpaceState::recovering:
      return "recovering";
    case SpaceState::unfounded:
      return "unfounded";
    case SpaceState::unknown:
      break;
  }
  return "unknown";
}

std::string space_state_why(SpaceState state) {
  switch (state) {
    case SpaceState::working:
      return {};
    case SpaceState::recovering:
      return "it recovers from the members that hold it";
    case SpaceState::unfounded:
      return "it waits to be founded, since no member that answered has ever voted in it. Run the act of founding (SpaceFounding::found) on one node, or "
             "restore a backup first";
    case SpaceState::unknown:
      break;
  }
  return "too few members have answered to say why";
}

SpaceFounding::SpaceFounding(Parts parts, SpaceFoundingOptions options) : _core(std::make_shared<Core>(std::move(parts), options)) {}
SpaceFounding::~SpaceFounding() { _core->stop(); }
void SpaceFounding::serve(std::string space, std::shared_ptr<DurableStore> store) { _core->serve(std::move(space), std::move(store)); }
void SpaceFounding::unserve(const std::string& space) { _core->unserve(space); }
void SpaceFounding::handle(std::span<const uint8_t> request, std::function<void(dannan::net::Bytes)> reply) { _core->handle(request, std::move(reply)); }
void SpaceFounding::found(std::string space, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                          std::function<void(FoundingReport)> done) {
  _core->begin(std::move(space), deadline, std::move(executor), std::move(done), false);
}
void SpaceFounding::look(std::string space, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                         std::function<void(FoundingReport)> done) {
  _core->begin(std::move(space), deadline, std::move(executor), std::move(done), true);
}
std::optional<SpaceState> SpaceFounding::state(const std::string& space) const { return _core->state(space); }
std::map<std::string, SpaceState> SpaceFounding::states() const { return _core->states(); }

}  // namespace dagda::agree
