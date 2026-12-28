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
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "dagda/agree/durable_store.h"
#include "dagda/export.h"
#include "dannan/agree/agreement.h"
#include "dannan/context.h"
#include "dannan/contract/time_source.h"
#include "dannan/crypto/ports.h"
#include "dannan/identity/node_id.h"
#include "dannan/net/message.h"
#include "dannan/status/log.h"

namespace dagda::agree {

namespace message {

/// One step of an act of founding, asked of one member: CONTROL lane.
inline constexpr dannan::net::MessageType founding = dannan::net::message_type("dagda/founding");
/// What that member's store could prove, and whether it did the step.
inline constexpr dannan::net::MessageType founding_reply = dannan::net::message_type("dagda/founding_reply");

/// Registers both types' wire rules, not the handler. Before the node starts, on every node.
/// @throws as dannan::Routes::add does.
DAGDA_EXPORT void register_founding_types(dannan::Routes& routes);

}  // namespace message

/// One member's part in an act of founding.
struct DAGDA_EXPORT FoundingMember {
  /// Where the member stands.
  enum class State {
    empty,        ///< Its store has kept nothing, so has never voted.
    bound,        ///< Bound to this act, and not voting.
    opened,       ///< Opened by an act of founding: it votes.
    kept,         ///< Its store has kept something, or cannot show that it never has.
    failed,       ///< Its store stopped on a fault.
    not_serving,  ///< It answered that it does not serve the space.
    silent,       ///< No usable answer; `why` says what came instead.
    retired,      ///< A first node of the space that has left the roster: passed over.
  };
  /// The member.
  dannan::identity::NodeId node;
  /// See State.
  State state = State::silent;
  /// Whether its store votes now.
  bool votes = false;
  /// In words, for an operator.
  std::string why;
};

/// What an act of founding did: evidence for every member, never a bare yes.
struct DAGDA_EXPORT FoundingReport {
  /// How it ended.
  enum class Result {
    founded,  ///< Every member that serves the space is open, and the space's table is agreed.
    already,  ///< The space has voted: there was nothing to found, and nothing was changed.
    held,     ///< Not founded. The members that hold it are named; the act may be run again.
  };
  /// See Result.
  Result result = Result::held;
  /// Every member of the agreed roster this node keeps, and every first node that is not in it.
  std::vector<FoundingMember> members;
  /// Why it is held; empty otherwise.
  std::string why;
};

/// Whether a space works on this node.
enum class SpaceState {
  working,     ///< This node's store votes.
  recovering,  ///< It does not vote yet, and a member that answered has voted: Agreement::recover().
  unfounded,   ///< It does not vote, and no member that answered has ever voted: found the space, or restore a backup.
  unknown,     ///< It does not vote, and too few members have answered to say why.
};

/// The state's name, as the status shows it.
DAGDA_EXPORT const char* space_state_name(SpaceState state) noexcept;
/// What is wrong and what an operator does about it, in a sentence; empty for `working`.
DAGDA_EXPORT std::string space_state_why(SpaceState state);

/// The times an act of founding keeps.
struct DAGDA_EXPORT SpaceFoundingOptions {
  /// From the last binding to the first opening: at least the agreement's own recovery wait, so that
  /// a promise given before a disk was replaced is past counting.
  std::chrono::milliseconds settle{11000};
  /// How long one member is given to answer one step.
  std::chrono::milliseconds ask{5000};
  /// How often the members are asked while a store here does not vote, for SpaceFounding::state().
  std::chrono::milliseconds look_every{30000};
};

/// Founds agreement spaces whose stores are all empty, as an operator's act; one for each node.
///
/// A new cluster needs none of this: its stores are made `fresh`. A space added to a running cluster,
/// or one whose nodes were upgraded from stores in memory, has no store that may vote and no majority
/// to recover from. The act asks every member of the agreed roster, binds every store, and opens them
/// only once all are bound. One member that does not answer holds it, by name; so does one a member
/// counts in its own roster and this node does not.
///
/// Thread-safe. Nothing here waits; completions are posted to the executor given.
class DAGDA_EXPORT SpaceFounding {
 public:
  /// A call's answer: the reply's payload, or why there is none.
  using Answer = std::function<void(std::optional<dannan::net::Bytes>, std::string)>;

  /// What it is made with; the references outlive it.
  struct Parts {
    /// This node.
    dannan::identity::NodeId self;
    /// The agreed roster as this node keeps it, itself included.
    std::function<std::set<dannan::identity::NodeId>()> members;
    /// The first nodes of the agreement's slot table.
    std::vector<dannan::identity::NodeId> genesis;
    /// Asks another node, answering once, at the deadline at the latest.
    std::function<void(const dannan::identity::NodeId&, dannan::net::MessageType, dannan::net::Bytes, std::chrono::milliseconds, Answer)> call;
    /// Runs a task later.
    std::function<void(std::chrono::milliseconds, std::function<void()>)> after;
    /// The steady time, by which an act ends.
    std::function<dannan::contract::TimePoint()> now;
    /// Agreement::found() for a space, the last step. Called only on a node that serves the space:
    /// one that does not may not propose in it, and asks a member that votes to do this.
    std::function<void(std::string, std::chrono::milliseconds, std::function<void(dannan::agree::Outcome)>)> agree;
    /// Where its own work runs.
    boost::asio::any_io_executor executor;
    /// Names each act.
    dannan::crypto::Entropy& entropy;
    /// Where it logs.
    dannan::status::ScopedLogger logger;
  };
  /// Makes no call until a space is served.
  explicit SpaceFounding(Parts parts, SpaceFoundingOptions options = {});
  /// An act under way is left as far as it got, and told `held`; run it again to finish it.
  ~SpaceFounding();
  SpaceFounding(const SpaceFounding&) = delete;
  SpaceFounding& operator=(const SpaceFounding&) = delete;

  /// Answers for `space` with `store`, the one the agreement serves it with.
  void serve(std::string space, std::shared_ptr<DurableStore> store);
  /// Stops answering for it.
  void unserve(const std::string& space);
  /// Answers a peer's `message::founding`; `reply` is given the payload of a `founding_reply` once.
  /// @throws dannan::net::DecodeError for a payload that is not one.
  void handle(std::span<const uint8_t> request, std::function<void(dannan::net::Bytes)> reply);

  /// Founds `space`, or finishes an act that was interrupted, here or on another node. Safe to repeat.
  /// This node need not serve the space.
  /// It destroys nothing, but where every member has lost the space it makes an empty one, so an
  /// operator with a backup restores that first.
  void found(std::string space, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(FoundingReport)> done);
  /// The first step alone: what every member says now. Changes nothing; `held` unless it is `already`.
  void look(std::string space, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(FoundingReport)> done);
  /// Whether `space` works here, from this node's store and the last answers heard; nothing for a
  /// space not served.
  std::optional<SpaceState> state(const std::string& space) const;
  /// The same for every space served here, by name.
  std::map<std::string, SpaceState> states() const;

 private:
  class Core;
  const std::shared_ptr<Core> _core;
};

}  // namespace dagda::agree
