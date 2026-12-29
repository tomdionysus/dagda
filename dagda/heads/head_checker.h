//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "dagda/contract/in_flight.h"
#include "dagda/contract/reachability.h"
#include "dagda/heads/head_check.h"
#include "dagda/heads/register_spaces.h"
#include "dagda/heads/spaces.h"
#include "dagda/store/local_store.h"
#include "dagda/store/messages.h"
#include "dannan/context.h"

namespace dagda::heads {

/// Runs the operator's check (head_check.h) for a node. It asks the members with message::check_objects, reads a
/// tree node here or from a member that has it, and changes nothing on either. One run at a time beside
/// begin_stop(), which any thread may call.
class DAGDA_EXPORT HeadChecker {
 public:
  /// An owner's state, as it answered.
  struct Owner {
    /// The domain it answers for.
    std::string domain;
    /// What it refers to; only a complete one is checked.
    contract::Reachability state;
    /// Why there is no whole state; empty when there is.
    std::string why;
  };
  /// What it works on; each outlives it.
  struct Services {
    dannan::Context& context;          ///< The node's Dannan context.
    const Spaces* spaces;              ///< The open spaces; null with heads off.
    const RegisterSpaces& registers;   ///< Those of them that are register spaces.
    const store::LocalStore& control;  ///< The CONTROL store, only ever looked at.
    /// What this node says of objects of one class, as it would answer a member.
    std::function<std::vector<store::message::Validity>(contract::RetentionClass, std::span<const contract::ObjectId>)> here;
    /// The owner's state, asked under whatever lock the owner needs; nothing when no owner is registered.
    std::function<std::optional<Owner>(const std::function<void()>& pause)> owner;
    std::filesystem::path state;  ///< The node's state directory, whose head-space directories are listed.
  };

  /// Starts nothing.
  explicit HeadChecker(Services services);
  HeadChecker(const HeadChecker&) = delete;
  HeadChecker& operator=(const HeadChecker&) = delete;

  /// One run, on the caller's thread. Waits on the devices and the network. Throws std::invalid_argument for a
  /// call time not above zero.
  HeadCheckReport run(const HeadCheckOptions& options, std::stop_token stop);
  /// Ends a run under way, its call in flight at once, and every later one as it begins.
  void begin_stop() { _stopping.request_stop(); }

 private:
  class Run;
  const Services _services;
  std::stop_source _stopping;
};

}  // namespace dagda::heads
