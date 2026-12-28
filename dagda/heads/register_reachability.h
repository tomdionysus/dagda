//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "dagda/contract/horizon.h"
#include "dagda/contract/reachability.h"
#include "dagda/export.h"
#include "dagda/heads/record.h"
#include "dagda/heads/register_spaces.h"
#include "dagda/heads/space.h"
#include "dannan/contract/time_source.h"

namespace dagda::store {
class LocalStore;
}  // namespace dagda::store

namespace dagda::heads {

class Space;
class Spaces;
class TreeNodeStore;

/// What the register spaces and the declared spaces open on this node refer to, as the collector asks it: Dagda's own
/// ReachabilityProvider, which the node always runs, unioned with an owner's when one is
/// registered (ledger::UnionReachability). A register's named objects are referenced DATA; the
/// nodes of each head's tree are referenced CONTROL. A space listed in `registers` but not open
/// in `spaces` is not answered for.
///
/// A declared space is any other tree space whose every usable head says its values name all they
/// reference (HeadFields::values_say_references). It is read by its tree: its nodes and the CONTROL its values
/// name are referenced CONTROL, the DATA they name referenced DATA. While a head of it holds a value that cannot say all, as
/// a merge may bring, every author it lists is clocked at zero and what the space claims stays. A tree space not declared, or
/// whose heads cannot be read, is not answered for, and its authors are withheld.
///
/// The release head is a digest of every open space's usable heads. A space with one head is
/// read at it and gives its clock; a space with several abstains from releasing anything: the
/// objects every one of its heads names stay referenced, and every author its heads' clocks list
/// is clocked at zero, so no claim they wrote is released. Across spaces an author's clock is
/// the lowest any space gives it.
///
/// What a running operation holds (Space::hold) stays referenced once its head is replaced. The held head leaves
/// the space's clock alone, so a long read stops no other release, unless what it names cannot be told in full.
///
/// A space answers only for what it claimed itself. Up to 0.5.0 every space of a node wrote under
/// the node's own id, so a clock entry under a node id, or under an author a space that is no
/// register space lists as well, says nothing of whose the claims are: both are clocked at zero,
/// in an owner's answer too once the two are unioned, and no claim under them is released.
///
/// Nothing says of an id that it WAS a node's once its node is forgotten, so an author is released
/// only when it is known to be a space's own: this node's by its author records, a peer's once
/// inventory() has read a commit's own word that its author is not the node that wrote it. In a
/// keep-both space every register standing gives it: the author in its dot beside the node it names.
/// In any space a plain commit of that peer's gives it whose registers name another node than the
/// commit's author, known by the head before it: a commit that is a head, or that a head joined where
/// that is a merge. What is not held here of these is asked of the peers; its hash is checked, so a peer
/// can withhold it and not forge it. One look goes through 32 commits, the heads among them; what a merge joins
/// past them is not looked at and proves nothing (merges_past_bound()). Any other is clocked at zero. The
/// node every register read names as its writer is a node id for good, whatever was proven, so an author
/// that is also a writer is not released. What was learnt of the authors a space's clock lists, that they are a space's own or a
/// node's id, is kept in a file of the space's (Replica::keep_author_proofs) and read again at the next
/// start. Where that file is lost, a peer's garbage waits until its author is shown again. A declared space's
/// commits name no writer, so a peer's author there is known by that peer's own answer: while a head lists one that
/// is not known, every active peer is asked which authors it made for the space (Exchange::peer_authors) and
/// which node id one of them replaced. A node answers for its own alone, so the garbage of one that left for good
/// before it was asked, or that lost its author record, waits with no limit.
///
/// It answers no retirements and no batches. With no owner its CONTROL epoch is the collector's, and
/// the node then sweeps only CONTROL a claim was released for here, as it does DATA.
///
/// Single owner: the collector's thread (or the node's maintenance lock) calls every operation
/// but open_spaces(), which is thread-safe. `registers` and `spaces` outlive it.
class DAGDA_EXPORT RegisterReachability final : public contract::ReachabilityProvider {
 public:
  /// Reads the spaces `registers` names through `spaces`; null `spaces` (heads off) answers as
  /// with no space open. `nodes` answers the ids of the nodes known now, this one's included;
  /// every id it has answered stays withheld, as a node away is known no longer. `time` dates the CONTROL
  /// epoch, the source the collector is given, and outlives it; null answers no epoch. `epoch_window` is how
  /// long an epoch stands while no head moves.
  RegisterReachability(RegisterSpaces& registers, Spaces* spaces, std::function<std::vector<NodeId>()> nodes,
                       const dannan::contract::TimeSource* time = nullptr, std::chrono::milliseconds epoch_window = std::chrono::minutes(5));

  /// How many register and declared spaces are open here: zero makes generation() zero, and the node's
  /// collector goes by its claims alone while no owner is registered either. Thread-safe; waits on nothing.
  size_t open_spaces() const;

  /// The names, in order, of the open spaces where the last look at the commits stopped at its bound with an author
  /// the space's heads list not yet known: such an author's released claims, and the objects they hold, stay until it
  /// commits again. Empty with none. Waits on nothing.
  std::vector<std::string> merges_past_bound() const;

  /// The declared spaces a head of which held a value that cannot say all it references when their release was last
  /// read, each as <name>:<key> with the first such key, in order: no claim of such a space is released until the
  /// value is written again. Empty with none. Waits on nothing.
  std::vector<std::string> values_unsaid() const;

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
  /// A digest of each open space's id and usable heads, and of the authors withheld and known; none with
  /// no space open, or while a space's heads cannot be read. Tries again first what inventory() could
  /// not read of a commit that tells an author, and asks again for the authors of a declared space still not
  /// known, which asks the peers: it waits on them, each question for
  /// ExchangeOptions::survey_call at most.
  std::optional<contract::Hash256> release_head() override;
  /// What the heads `head` was answered for refer to, and their clock. Throws
  /// std::invalid_argument for a head this provider did not answer. A head that cannot be read
  /// now makes it incomplete.
  contract::Reachability release(const contract::Hash256& head) override;
  /// The spaces' epoch, none with no space open or no time source: a new one whenever generation() has
  /// moved since the last was answered, and once the last has stood the window. What a running commit
  /// staged is kept by its claims and by the grace on its age.
  std::optional<contract::ControlEpoch> control_epoch() override;
  /// Runs `removal` where `sequence` is the epoch last answered; the collector's thread alone moves it.
  bool within_control_epoch(uint64_t sequence, const std::function<void()>& removal) override;
  /// Nothing: register spaces keep no retirements.
  void collect_garbage(const contract::GarbageCollection&) override;

 private:
  // One open space as a release head named it.
  struct HeldSpace {
    SpaceId id{};
    std::vector<HeadIdentity> heads;
    // The views running operations hold of heads replaced since.
    std::vector<SpaceView> held;
  };
  // A release head's answer: its spaces, the authors listed elsewhere, which are clocked at zero,
  // and the only ones that are not, those known to be a space's own.
  struct Release {
    contract::Hash256 head{};
    std::vector<HeldSpace> spaces;
    std::set<NodeId> elsewhere;
    std::set<NodeId> spaces_own;
  };
  // The open spaces answered for, in id order; a declared one has no map.
  struct Open {
    SpaceId id{};
    std::shared_ptr<const RegisterMap> map;
  };
  std::vector<Open> open() const;
  // The authors listed by the open spaces that are neither a register space nor declared. Throws when a head cannot be read.
  std::set<NodeId> listed_elsewhere() const;
  // The first key under `head` whose value cannot say all it references, none when all do: read once for a head, then kept.
  std::optional<std::string> unsaid_key(const Space& space, const SpaceView& head, const TreeNodeStore& nodes, const std::function<void()>& pause);
  // Takes as a space's own the author of each commit that proves it is no node's id: of the space's usable
  // heads, and of those a merge among them joined. A commit that could not be read leaves the space in `_unread`.
  void prove(const Open& entry, Space& space, const std::function<void()>& pause);
  // prove() for a declared space: asks the active peers which authors are theirs, once, while its heads list one that
  // is not known. One still not known, or a head that cannot be read, leaves the space in `_unread`.
  void ask_authors(const SpaceId& id, Space& space, const std::function<void()>& pause);
  // The commit `hash` names, held here or else from a peer that holds it (Exchange::fetch_record); none where none gave it.
  std::optional<Record> commit_of(const SpaceId& id, Space& space, const Hash256& hash, const std::function<void()>& pause) const;

  // Takes what each space of `spaces` not yet asked has kept of its clock's authors.
  void recall(const std::vector<Open>& spaces);
  // Has each space of `spaces` keep what is known of its clock's authors; one whose heads cannot be read
  // now keeps what it had, and what contradicts that.
  void remember(const std::vector<Open>& spaces);

  RegisterSpaces& _registers;
  Spaces* const _spaces;
  const std::function<std::vector<NodeId>()> _nodes;
  // Every node id `_nodes` has answered, a register read named, or an author record replaced.
  std::set<NodeId> _known_nodes;
  // The peers' authors a commit has shown, or the peer has said, to be a space's own.
  std::set<NodeId> _proven;
  // Of each space, the commits looked at last that have told what they can.
  std::map<SpaceId, std::set<Hash256>> _told;
  // The spaces a commit of which could not be read, and the declared ones with an author not known: tried again at
  // every release head.
  std::set<SpaceId> _unread;
  // The spaces whose merges joined more commits than one look goes through, an author still not known.
  std::set<SpaceId> _past_bound;
  // The open spaces whose kept proofs are in the two sets above.
  std::set<SpaceId> _recalled;
  // Of the declared heads judged, the first key whose value cannot say all; none when all do.
  std::map<Hash256, std::optional<std::string>> _judged;
  // The declared spaces with such a value as their release was last read, and its key.
  std::map<SpaceId, std::string> _unsaid;
  // The release heads answered, the newest last; a few are kept.
  std::vector<Release> _releases;
  std::optional<uint64_t> _last_stamp;
  // Dates the epoch; none answers none.
  const dannan::contract::TimeSource* const _time;
  const std::chrono::milliseconds _epoch_window;
  std::optional<contract::ControlEpoch> _epoch;
  // generation() when the epoch began.
  uint64_t _epoch_stamp = 0;
};

/// The CONTROL objects named by the heads of the tree spaces RegisterReachability does not answer for, for repair, which
/// brings what of these the node lacks. They are the spaces open here that are neither register spaces nor declared,
/// always; and, while the inventory is not whole, the others too, since RegisterReachability stops at the first tree
/// node it cannot read and names nothing of that tree. The collector never hears of this list. The values of an
/// undeclared space may name what its codec does not report, and that is not in this list either: only declaring the
/// space (SpaceSpec::values_say_references) makes the list whole.
///
/// It reads what this node holds and asks no peer. A tree node not here is named itself, and what is under it is
/// named by a later look, once the node has come.
///
/// Single owner: the thread that runs repair. What it is given outlives it.
class DAGDA_EXPORT HeadsControl {
 public:
  /// Reads the spaces open in `spaces` (null: none), those `registers` names among them, their tree nodes from `control`.
  HeadsControl(const RegisterSpaces& registers, const Spaces* spaces, store::LocalStore& control);

  /// What named() waits on.
  static constexpr dannan::sched::Waits named_waits = dannan::sched::Waits::state_device | dannan::sched::Waits::locks;
  /// What every usable head of those spaces names now, never null. `answered_too`: the inventory is not whole, so the
  /// register spaces and the declared ones are read as well. The same handle until the answer changes: heads that have
  /// not moved are read again only while some part of them could not be. `pause` is called between nodes and may throw.
  std::shared_ptr<const contract::NamedControl> named(bool answered_too, const std::function<void()>& pause);

 private:
  const RegisterSpaces& _registers;
  const Spaces* const _spaces;
  store::LocalStore& _control;
  // The last answer, the heads it is of, and whether every part of them was read.
  std::shared_ptr<const contract::NamedControl> _last;
  Hash256 _heads{};
  bool _whole = false;
};

/// Why an inventory of the register spaces `registers` names and of the declared spaces, stamped `generation` by a
/// RegisterReachability over the same `spaces`, no longer describes them: an exchange knows of a
/// newer generation than its space holds, or the stamp has moved since. Nothing while it still
/// does. Unlike the provider it is thread-safe, for a delete that must not wait on a pass; it
/// waits on the spaces' locks alone.
std::optional<std::string> registers_behind(const RegisterSpaces& registers, const Spaces* spaces, uint64_t generation);

/// How many of the register spaces `registers` names are open in `spaces`, and how many declared
/// spaces beside them (none with null `spaces`), as RegisterReachability::open_spaces() counts them. Thread-safe, as registers_behind().
size_t open_register_spaces(const RegisterSpaces& registers, const Spaces* spaces);

/// How far the usable heads of `id` have come, and whether RegisterReachability lists the space; nothing for one not
/// open in `spaces`. By the heads' records alone: no tree is read. Thread-safe; waits on the spaces' locks and the state
/// device. Throws when a head cannot be read.
std::optional<contract::SpaceHeads> space_heads(const RegisterSpaces& registers, const Spaces* spaces, const SpaceId& id);

}  // namespace dagda::heads
