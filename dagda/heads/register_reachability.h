//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "dagda/contract/reachability.h"
#include "dagda/heads/record.h"
#include "dagda/heads/register_spaces.h"

namespace dagda::heads {

class Spaces;

/// What the register spaces open on this node refer to, as the collector asks it: Dagda's own
/// ReachabilityProvider, which the node always runs, unioned with an owner's when one is
/// registered (ledger::UnionReachability). A register's named objects are referenced DATA; the
/// nodes of each head's tree are referenced CONTROL. A space listed in `registers` but not open
/// in `spaces` is not answered for.
///
/// The release head is a digest of every open space's usable heads. A space with one head is
/// read at it and gives its clock; a space with several abstains from releasing anything: the
/// objects every one of its heads names stay referenced, and every author its heads' clocks list
/// is clocked at zero, so no claim they wrote is released. Across spaces an author's clock is
/// the lowest any space gives it.
///
/// A space answers only for what it claimed itself. Up to 0.5.0 every space of a node wrote under
/// the node's own id, so a clock entry under a node id, or under an author a space that is no
/// register space lists as well, says nothing of whose the claims are: both are clocked at zero,
/// in an owner's answer too once the two are unioned, and no claim under them is released.
///
/// It answers no retirements, no batches and no CONTROL epoch: with no owner, CONTROL is never
/// swept.
///
/// Single owner: the collector's thread (or the node's maintenance lock) calls every operation
/// but open_spaces(), which is thread-safe. `registers` and `spaces` outlive it.
class RegisterReachability final : public contract::ReachabilityProvider {
 public:
  /// Reads the spaces `registers` names through `spaces`; null `spaces` (heads off) answers as
  /// with no space open. `nodes` answers the ids of the nodes known now, this one's included;
  /// every id it has answered stays withheld, as a node away is known no longer.
  RegisterReachability(RegisterSpaces& registers, Spaces* spaces, std::function<std::vector<NodeId>()> nodes);

  /// How many register spaces are open here: zero makes generation() zero, and the node's
  /// collector rests while no owner is registered either. Thread-safe; waits on nothing.
  size_t open_spaces() const;

  /// A digest of each open space's id, current generation and revision, and usable heads: it
  /// moves whenever a head is accepted or goes, whatever their generations. Zero with none open.
  uint64_t generation() override;
  /// The last inventory's stamp while no exchange knows of a newer generation than its space
  /// holds and generation() has not moved since; UINT64_MAX otherwise, which keeps the gates shut.
  uint64_t known_generation() override;
  /// What each open space's current view refers to and what each usable head does, stamped as
  /// generation() with the heads it read. A space with no view yet, an accepted head that cannot
  /// be read here, or a node or object list that cannot, makes it incomplete; `pause`'s
  /// MaintenanceStopping goes through.
  contract::Reachability inventory(const std::function<void()>& pause) override;
  /// A digest of each open space's id and usable heads, and of the authors withheld; none with
  /// no space open, or while a space's heads cannot be read.
  std::optional<contract::Hash256> release_head() override;
  /// What the heads `head` was answered for refer to, and their clock. Throws
  /// std::invalid_argument for a head this provider did not answer. A head that cannot be read
  /// now makes it incomplete.
  contract::Reachability release(const contract::Hash256& head) override;
  /// None: register spaces stage no CONTROL, and with no owner CONTROL is not swept.
  std::optional<contract::ControlEpoch> control_epoch() override;
  /// False: there is no epoch to hold.
  bool within_control_epoch(uint64_t sequence, const std::function<void()>& removal) override;
  /// Nothing: register spaces keep no retirements.
  void collect_garbage(const contract::GarbageCollection&) override;

 private:
  // One open space as a release head named it.
  struct HeldSpace {
    SpaceId id{};
    std::vector<HeadIdentity> heads;
  };
  // A release head's answer: its spaces, and the authors clocked at zero whatever they list.
  struct Release {
    contract::Hash256 head{};
    std::vector<HeldSpace> spaces;
    std::set<NodeId> nodes;
    std::set<NodeId> elsewhere;
  };
  // The open spaces with their maps, in id order.
  struct Open {
    SpaceId id{};
    std::shared_ptr<const RegisterMap> map;
  };
  std::vector<Open> open() const;
  // The authors the open spaces that are no register space list. Throws when a head cannot be read.
  std::set<NodeId> listed_elsewhere() const;

  RegisterSpaces& _registers;
  Spaces* const _spaces;
  const std::function<std::vector<NodeId>()> _nodes;
  // Every node id `_nodes` has answered.
  std::set<NodeId> _known_nodes;
  // The release heads answered, the newest last; a few are kept.
  std::vector<Release> _releases;
  std::optional<uint64_t> _last_stamp;
};

}  // namespace dagda::heads
