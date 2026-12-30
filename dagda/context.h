//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <atomic>
#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/domain/domain.h"
#include "dagda/export.h"
#include "dagda/heads/caught_up.h"
#include "dagda/heads/operation_hold.h"
#include "dagda/heads/register_map.h"
#include "dagda/heads/register_spaces.h"
#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dagda/lease/keeper.h"
#include "dagda/lease/lease.h"
#include "dagda/store/data_work.h"
#include "dagda/store/distributed_store.h"
#include "dagda/store/io_pressure.h"
#include "dagda/store/object_id.h"
#include "dannan/sched/walk.h"
#include "dannan/sched/work.h"

// What a hosted system holds of the store (requirements C1, C2): the
// design's nouns, built over a dagda::Node and handed to the system beside
// Dannan's Context. Written as a specification: every operation states what
// it waits on and its thread safety; every asynchronous operation takes a
// deadline and the caller's executor and posts its completion there, never
// inline, at the latest when the deadline passes; every blocking form of
// version 1 is a wait on that completion, never another code path, and must not
// be called from one of the io context's threads; nothing that happened on more
// than one node is a bare boolean. Every noun is thread-safe.
//
// Version 2's blocking forms for Macha (the maintainer, 2026-11-14, the route: the Context
// serves every store call Macha makes, with Macha's semantics) run on the
// caller's own thread with no worker hop, as Macha's store calls did, and take
// any deadline from their options, zero being none of its own. A cancellation
// or progress counter a caller hands in is co-owned by the store for as long as
// its work runs (read and write requirement 5).
//
// Version 1 is frozen at 0.1.4 (the maintainer, 2026-11-13): Domains, Objects (with the
// instant delete), Claims, Leases, Tickets and, on one node, Heads; it is what
// Macha's port builds on, and it stays served. Version 2 adds the three-systems
// design's nouns slice by slice, from slice 1 the change notice (Heads::watch,
// Heads::changed), and is frozen at slice 4: until then a hosted system built
// against it is built against a contract still growing, pinned to a slice's tag.
namespace dagda {

class Node;

/// The contract's version, the newest this library serves. A hosted system states the
/// version it was built against (Context::check_version, Context::require_version):
/// this one, the frozen one, or any between; anything else is refused. Each version
/// only adds to the one before, so every version from the frozen one up is served:
/// 1 (Macha's port), 2, 3, 4, 5, 6, 7, 8 and 9. 3: registers() (D6, 0.5.0). 4: Heads::lookup and
/// Heads::list, an owner's reads of its own tree (0.5.1). 5: Heads::caught_up and
/// Heads::watch_caught_up, the caught-up signal. 6: Leases::release, Leases::take_over and
/// an absence window per acquire. 7: Objects::copies, the copy count. 8: CONTROL owed
/// copies (a CONTROL offer or claim short of its scope owes the rest, paid as nodes return)
/// and Control::copies, the CONTROL copy count. 9: whether this node's files were restored from a
/// backup (Heads::restored and its watch, state_restored), and Control::offer bounded by the
/// caller's deadline, every node asked at once, with its asynchronous form; ControlOffer names
/// the nodes given up on and those absent.
inline constexpr uint32_t context_version = 9;
/// The oldest contract version served: version 1, frozen at 0.1.4, what Macha's port builds on.
inline constexpr uint32_t context_version_frozen = 1;

/// A version check's evidence: what the system was built against, what this
/// library serves, and why it was refused.
struct DAGDA_EXPORT VersionCheck {
  bool accepted = false;       ///< `built_against` lies between context_version_frozen and context_version.
  uint32_t built_against = 0;  ///< The version the hosted system asked for.
  uint32_t served = 0;         ///< The newest version this library serves, context_version.
  std::string why;             ///< Empty when accepted; otherwise the versions served and that the system must be rebuilt.
};

/// Thrown by Context::require_version for a version this library does not serve; what()
/// is the refusal's reason, VersionCheck::why.
class DAGDA_EXPORT ContextVersionMismatch final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// The store's types the contract names, brought into dagda:: so a hosted system
// spells them dagda::ObjectId and so on; each is documented where it is declared,
// in dagda/store.
using store::Durability;
using store::ObjectId;
using store::ReadOptions;
using store::ReadResult;
using store::RemoveEvidence;
using store::RemoveState;
using store::Ticket;
using store::UnreferencedEvidence;
using store::UnreferencedObject;
using store::UnreferencedQuery;
using store::WriteEvidence;
using store::WriteOptions;
using store::WriteScope;

/// What a claim came to. `finished`: it ran to its end before the deadline;
/// then `unheld` names, sorted, the objects left unclaimed (DATA: no node claimed it, since none
/// present holds it or those that may are in `given_up`; CONTROL: this node lacks it and could not
/// fetch it), and `held_here` (CONTROL) whether the rest are claimed here, false when there is no
/// rest. Otherwise
/// `why` says what stopped it or that the deadline passed; a claim still
/// running then may yet land, and claiming again is harmless.
struct DAGDA_EXPORT ClaimEvidence {
  contract::RetentionClass type = contract::RetentionClass::data;  ///< The class claimed, as asked.
  size_t sought = 0;                                               ///< How many ids were asked for, duplicates counted.
  bool finished = false;                                           ///< The claim ran to its end before the deadline.
  std::vector<ObjectId> unheld;                                    ///< The objects, sorted, that were not claimed.
  bool held_here = false;                                          ///< CONTROL: the rest are claimed here.
  std::string why;                                                 ///< What stopped it, or that the deadline passed.
  /// CONTROL: present nodes asked that had not taken the claim by the deadline; DATA: present
  /// nodes that did not answer in time. Sorted (contract version 9).
  std::vector<dannan::identity::NodeId> given_up;
  /// CONTROL: the claim fell short of its scope; the rest is owed under the same dot
  /// (contract version 9).
  bool owed = false;
};

/// What opening a head space came to. `opened`: it replayed and stands at
/// `generation`. Otherwise `why` says what stopped it or that the deadline passed;
/// an open still running then may yet land, and opening again says so.
struct DAGDA_EXPORT SpaceOpened {
  bool opened = false;      ///< The space replayed and is open on this node.
  heads::SpaceId space{};   ///< The space's id in this node's domain, set whether or not it opened.
  uint64_t generation = 0;  ///< The generation it stands at once open.
  std::string why;          ///< What stopped it, or that the deadline passed; empty when opened.
  /// Opened, but Dannan refused one of the space's adverts here (its cap on a node's adverts): the
  /// space works, by notice, and its peers do not see its generation. `adverts_why` says which and why.
  bool adverts_refused = false;
  std::string adverts_why;  ///< With `adverts_refused`, the advert refused and Dannan's words.
  /// A keep-both space this node holds no head of yet, while these members have not said they
  /// read the form: it is open, and its founding is refused (heads::FormNotRead) until they are
  /// upgraded and heard, or retired. Nothing is written, and it is never founded as
  /// later-write-wins instead. Empty otherwise.
  std::vector<heads::NodeId> form_not_read;
};

/// How much a head read is asked to do: heads::Space's three.
enum class HeadRead : uint8_t {
  current,   ///< The newest decoded state this node holds; never reads (heads::Space::current_waits).
  local,     ///< This node's own head, every commit it has made or accepted, no peer asked (heads::Space::local_waits).
  converged  ///< The state at the newest generation known, which can be a merge (heads::Space::converged_waits).
};

/// What a head read came to. `finished`: it could happen, and `view` is what it found,
/// empty for finding nothing. Otherwise `why` says why it could not, or that the
/// deadline passed, and `stopped` that a long walk was told to stop.
///
/// A space with no head here whose founding is refused for now (a keep-both one, while a member has
/// not said it reads the form) is finished with no view only when every agreed member and active
/// peer has answered that it holds no head of it. While one is away, silent, or gives an answer
/// that does not say, the read is unfinished and `why` names it.
///
/// A converged read that finished with a view may not have heard every member: `view->unheard` names
/// those it did not, and `view->short_why` what its time point cut off. It is whole when both are empty.
struct DAGDA_EXPORT HeadReadEvidence {
  bool finished = false;                 ///< The read could happen.
  bool stopped = false;                  ///< A long walk was told to stop (contract::MaintenanceStopping).
  std::optional<heads::SpaceView> view;  ///< What it found; empty for nothing.
  std::string why;                       ///< Why it could not, or that the deadline passed.
};

/// What asking for a hold came to (Context::Heads::hold).
struct DAGDA_EXPORT HoldOpened {
  std::shared_ptr<heads::OperationHold> hold;  ///< The hold; none when it was refused.
  std::string why;                             ///< What refused it; empty with a hold.
};

/// What a CONTROL put under a writer's hold came to (Context::Control::put, contract version 10).
struct DAGDA_EXPORT ControlPut {
  bool held = false;        ///< Claimed for the put and durable here.
  bool put_closed = false;  ///< The hold's number was closed here already: put again under a new hold.
  std::string why;          ///< Why it is not held; empty when it is.
};

/// How a mutation settled, for a host deciding what to do next without reading MutationEvidence::why.
/// Exactly one holds for every evidence returned.
enum class MutationSettled : uint8_t {
  /// It may yet land: the deadline answered first, or it failed after this node took it. Read, or
  /// let the caller's identity tell, before writing again. The default, so evidence no path set
  /// reads this way and never as refused.
  may_land,
  finished,           ///< It ran to its end before the deadline: `outcome` says what it did.
  short_of_majority,  ///< It stands on this node, and no majority was seen to hold it: see `short_of_majority`.
  refused,            ///< Nothing was written, by this call or an earlier attempt of it: `why` says what refused it.
  stopped,            ///< A long walk was told to stop (contract::MaintenanceStopping); read before writing again.
};

/// What a mutation came to. `finished`: it ran to its end before the deadline, and
/// `outcome` says what it did. Otherwise `why` says what refused it or that the deadline
/// passed, in which case it may yet land, and the caller's identity will tell;
/// `stopped` that a long walk was told to stop. `settled` says which, as one value.
///
/// In a space whose commits need a majority (heads::SpaceSpec::majority,
/// heads::RegisterOptions::majority), a commit fewer nodes took by then is unfinished with
/// `short_of_majority`, and `outcome` is the commit that stands on this node: it is owed to the
/// peers and may reach them all the same, but may not yet outlive this node. The next commit
/// here that a majority holds confirms it too. The majority is of the cluster's agreed members,
/// those away included. `held`, `needed` and `members` count the nodes for every commit, finished
/// or short, so no answer claims more nodes than hold it.
struct DAGDA_EXPORT MutationEvidence {
  MutationSettled settled = MutationSettled::may_land;  ///< How it settled; agrees with the flags below.
  bool finished = false;                                ///< The mutation ran to its end before the deadline.
  bool stopped = false;                                 ///< A long walk was told to stop (contract::MaintenanceStopping).
  std::optional<heads::CommitOutcome> outcome;          ///< What it did, when finished or short of its majority.
  std::string why;                                      ///< What refused it, or that the deadline passed.
  bool short_of_majority = false;                       ///< It stands on this node, and no majority was seen to hold it.
  /// With an `outcome`: the nodes seen to hold the commit, this one included. It answers as soon as
  /// `needed` hold it, so it is not a count of all that do; 1 where the space asks no majority.
  size_t held = 0;
  size_t needed = 0;   ///< With an `outcome`: the nodes that had to hold it, a majority of `members` where the space asks one, else 1.
  size_t members = 0;  ///< With an `outcome`: the cluster's agreed members when it answered, those away included.
  /// With `short_of_majority`, and only then: the agreed members not seen to hold the commit, by id
  /// and in order, in two lists by what was asked of them. With `held` they make up `members`.
  /// Neither says that a member is away or does not hold it: an answer that was lost leaves a member
  /// that holds the commit in `unconfirmed`. A finished commit names nobody, since it answers at the
  /// first majority and does not wait for the rest.
  ///
  /// `not_offered`: not active in this node's roster when the commit was to be offered, so nothing was
  /// sent. That is this node's view, and no proof that the member is down.
  std::vector<heads::NodeId> not_offered = {};
  std::vector<heads::NodeId> unconfirmed = {};  ///< Offered the commit, and did not confirm in time that it holds it.
};

/// The heads of a space as this node holds them. `known`: the space is open here, and
/// otherwise `why` says what stopped it.
struct DAGDA_EXPORT HeadsEvidence {
  bool known = false;         ///< The space is open on this node.
  heads::HeadsReport report;  ///< The heads this node holds (heads::Space::heads).
  /// How it stands with the peers (dagda.heads.* carries the same); default when the
  /// space has no exchange here.
  heads::ExchangeStatus status;
  heads::ConvergenceDemandDiagnostics convergence;  ///< The exchange's convergence demand; default when it has none.
  heads::OwedBacklog owed;                          ///< What this node still owes its peers of the space.
  std::string why;                                  ///< Why it is not known: heads off, or no such space open here.
};

/// A watch on a space (D4). `watching`: the space is open here, and `token` withdraws the
/// watch; otherwise `why` says why not.
struct DAGDA_EXPORT HeadWatch {
  bool watching = false;  ///< The watch is in place.
  uint64_t token = 0;     ///< Passed to Context::Heads::unwatch to withdraw it.
  std::string why;        ///< Why not: heads off, or no such space open here.
};

/// The keys whose entries differ between two heads (D4). `finished`: they could be read,
/// and `page` is a page of them, empty for none; otherwise `why` says why they could not.
struct DAGDA_EXPORT HeadChanges {
  bool finished = false;                               ///< The keys could be read.
  dannan::sched::Page<std::string, std::string> page;  ///< A page of the differing keys, in key order.
  std::string why;                                     ///< Why they could not be read.
  /// Not finished because a head compared stands here no longer, and what it named may be gone: read the space
  /// anew instead, at the head as it is now.
  bool read_again = false;
};

/// One key of an owner's tree, read through Context::Heads::lookup. `finished`: it could be
/// read, and `value` is what the key holds, none when absent; otherwise `why` says why not, or
/// that the deadline passed. `at` is the head it read.
template <class Value>
struct HeadLookup {
  bool finished = false;                         ///< The key could be read.
  std::optional<Value> value;                    ///< The key's value; none when absent.
  heads::HeadIdentity at;                        ///< The head it was read at.
  heads::ViewFrom from = heads::ViewFrom::held;  ///< Where the answer came from: the view it read's (contract version 10).
  std::string why;                               ///< Why not, or that the deadline passed.
  bool read_again = false;                       ///< Not finished, as HeadChanges::read_again: never an answer that the key is absent.
};

/// A page of an owner's tree under a prefix, read through Context::Heads::list, with
/// `finished`, `at` and `why` as a lookup's. The page's `next` continues it; its `stopped` says
/// whether the prefix ended, the operations ran out or the deadline came.
template <class Value>
struct HeadListing {
  bool finished = false;                                                 ///< The page could be read.
  dannan::sched::Page<std::pair<std::string, Value>, std::string> page;  ///< The entries, in key order.
  heads::HeadIdentity at;                                                ///< The head it was read at.
  heads::ViewFrom from = heads::ViewFrom::held;                          ///< As HeadLookup::from.
  std::string why;                                                       ///< Why not, or that the deadline passed.
  bool read_again = false;                                               ///< Not finished, as HeadChanges::read_again: drop the pages read already.
};

/// Whether this node is caught up with its peers in one space (Context::Heads::caught_up). A host
/// acts on `caught_up` alone; the rest is evidence for Status and audit. A peer's head is covered
/// when it is this node's committed head, an ancestor of it, or held here with a clock the committed
/// head's covers. The members are those of Dannan's agreed roster (Context::Nodes::members()); one
/// not active is unheard. A space with SpaceSpec::majority is caught up when this node and the
/// members it covers are more than half of the members, the set a majority write counts: one that
/// stopped in an orderly way, or has not opened the space, is counted and not covered. Any other
/// counts the holders, the members less this node, those where the space is not open and the
/// departed (stopped in an orderly way, drained or stood down). It is caught up when this node heard
/// every active holder, heard more than half of the holders, this node counted, and covers every
/// holder it heard: a node cut off from most of the cluster is never caught up, a member down past
/// dead_after does not hold the rest back, and with no peer holding the space it is caught up, with
/// `peers_compared` zero. `unheard` names every member not heard, the departed included, so a host
/// that needs all checks that it is empty. A head only an unheard member has is as lost as that
/// member, unless the write asked for a majority (RegisterOptions::majority). A node-local space is
/// always caught up.
struct DAGDA_EXPORT CaughtUp {
  bool finished = false;                  ///< An answer could be had: the space is open here and the node is not stopping.
  bool caught_up = false;                 ///< What a host acts on.
  size_t peers_compared = 0;              ///< Peers whose heads were compared.
  std::vector<heads::BehindPeer> behind;  ///< Every head a holder has that this node does not cover.
  std::vector<heads::NodeId> unheard;     ///< Members that did not answer (for a fresh answer, not since the call), the departed included.
  heads::HeadIdentity at;                 ///< This node's committed head, the one compared.
  std::string why;                        ///< Why there is no answer: heads off, no such space open here, or stopping.
};

/// A watch on a space's caught-up signal. `watching`: it is in place, and `token` withdraws it
/// (Context::Heads::unwatch_caught_up); otherwise `why` says why not.
struct DAGDA_EXPORT CaughtUpWatch {
  bool watching = false;  ///< The watch is in place.
  uint64_t token = 0;     ///< Passed to Context::Heads::unwatch_caught_up to withdraw it.
  std::string why;        ///< Why not: heads off, or no such space open here.
};

/// Whether this node's files are its own or an older copy put back. A value is added only with a new
/// contract version; a host refuses one it does not know.
enum class RestoreAnswer : uint8_t {
  /// It cannot be told: the file system keeps no birth time, the files come from before 0.8.6 and
  /// this is their first run on it, or the record of restores cannot be read. Never to be taken for
  /// "not restored".
  cannot_tell = 0,
  restored = 1,       ///< They were put back: `marks` says when, and how it was found.
  own_unchecked = 2,  ///< Their own by the files alone: no peer was compared since the open.
  own_checked = 3,    ///< Their own by the files, and no head of the `peers_compared` peers says otherwise.
};

/// What is known of a restore, of one space's files or of the state directory's (Context::Heads::restored,
/// Context::state_restored). A whole file system or machine put back brings its birth times with it,
/// so only a peer can show that one.
struct Restored {
  bool finished = false;                              ///< The question could be asked.
  RestoreAnswer answer = RestoreAnswer::cannot_tell;  ///< What a host acts on.
  std::vector<heads::RestoreMark> marks;              ///< The restores found and not cleared, the oldest first.
  uint64_t own_since_unix_ms = 0;                     ///< When these files were first recorded as this node's own: no restore before it can be told of.
  size_t peers_compared = 0;                          ///< Peers whose every head was taken since the open; none for the state directory.
  std::string why;                                    ///< Why not finished: heads off, or no such space open here.
};

/// A watch on a space's restores. `watching`: it is in place, and `token` withdraws it
/// (Context::Heads::unwatch_restored); otherwise `why` says why not.
struct RestoredWatch {
  bool watching = false;  ///< The watch is in place.
  uint64_t token = 0;     ///< Passed to Context::Heads::unwatch_restored to withdraw it.
  std::string why;        ///< Why not: heads off, or no such space open here.
};

/// What a register commit came to (D6): the mutation's evidence, and each key's new version
/// for the next conditional write. A conditional write refused on this node's view commits
/// nothing: `conflict` names the key, `found` the register its parent held (none when
/// absent), and `mutation.why` the reason. `written` is filled for a commit short of its
/// majority too (MutationEvidence::short_of_majority): the write stands here at that version.
struct DAGDA_EXPORT RegisterEvidence {
  MutationEvidence mutation;                              ///< The commit's evidence, as a head mutation's.
  std::map<std::string, heads::RegisterVersion> written;  ///< Each key written, with its new version.
  std::optional<std::string> conflict;                    ///< The key whose condition failed, when one did.
  std::optional<heads::Register> found;                   ///< The register that key's parent held; none when absent.
  /// Refused, nothing written, because these members have not said they read the keep-both form:
  /// a founding or a reform (heads::FormNotRead), retried once they are heard or retired.
  std::vector<heads::NodeId> form_not_read;
};

/// A register read (D6). `finished`: it could happen, and `value` is what it found, none
/// for nothing; otherwise `why` says why not, or that the deadline passed. `at` is the head
/// it read, so a host that loads at the current view chains watch notices on from there.
///
/// No peer is asked: a node cut off or behind answers from the head it holds, and `from` says which
/// view that was: `held` for one no converged read has stood on, `converged`, or
/// `own_head_after_failure` when the last converged read could not merge the heads. A host that
/// refuses on finding nothing reads the space converged first (HeadRead::converged), then the key
/// at that head.
struct DAGDA_EXPORT RegisterRead {
  bool finished = false;                 ///< The read could happen.
  std::optional<heads::Register> value;  ///< What it found; none for nothing.
  /// The key's other registers, in a space that keeps both of two writes neither of which had
  /// seen the other: held until the owner settles them. Empty for nearly every key.
  std::vector<heads::Register> siblings;
  heads::HeadIdentity at;  ///< The head it read.
  /// Where the answer came from: the view it read's (contract version 10). `named` for a read at a head the caller named.
  heads::ViewFrom from = heads::ViewFrom::held;
  std::string why;          ///< Why not, or that the deadline passed.
  bool read_again = false;  ///< Not finished, as HeadChanges::read_again: never an answer that the key is absent.
};

/// A page of live registers under a prefix (D6), with `finished`, `at` and `why` as a read's.
struct DAGDA_EXPORT RegisterList {
  bool finished = false;                                                           ///< As RegisterRead::finished.
  dannan::sched::Page<std::pair<std::string, heads::Register>, std::string> page;  ///< The live registers, key and register, in key order.
  heads::HeadIdentity at;                                                          ///< The head it read.
  heads::ViewFrom from = heads::ViewFrom::held;                                    ///< As RegisterRead::from.
  std::string why;                                                                 ///< As RegisterRead::why.
  bool read_again = false;                                                         ///< Not finished, as HeadChanges::read_again: drop the pages read already.
};

/// A page of the keys whose registers differ between two heads (D6), both sides.
struct DAGDA_EXPORT RegisterChanges {
  bool finished = false;                                         ///< The two heads could be compared.
  dannan::sched::Page<heads::RegisterChange, std::string> page;  ///< The differing keys, each with both sides.
  std::string why;                                               ///< Why not, or that the deadline passed.
  bool read_again = false;                                       ///< Not finished, as HeadChanges::read_again.
};

/// The store as a hosted system holds it: one noun per part of the design, each reached
/// through an accessor and each thread-safe. Made by the node, for the node's life; the
/// references the accessors return live as long as the Context.
///
/// Common to every asynchronous operation unless its comment says otherwise: the completion
/// is posted to the caller's `executor`, never called inline, exactly once, at the latest
/// when `deadline` passes (then with evidence saying so, and the work may yet land). A
/// deadline that is not positive throws std::invalid_argument before anything starts.
/// The blocking form beside it is the same operation, started on the node's executor and
/// waited for on the calling thread; it must not be called from one of the io context's
/// threads, and throws std::runtime_error if the completion has not arrived five seconds
/// past the deadline.
class DAGDA_EXPORT Context {
 public:
  /// The domains this node holds. Until the catalogue (a head space, step 4)
  /// a node holds the one domain it was opened with, v1 (Macha's) by
  /// default. Waits on nothing.
  class Domains {
   public:
    /// Waits on nothing: the domain is the node's options.
    static constexpr dannan::sched::Waits list_waits = dannan::sched::Waits::none;
    /// Every domain this node holds: today the one it was opened with.
    std::vector<domain::Domain> list() const;
    /// The domain `id` names. Nothing for a domain this node does not hold.
    std::optional<domain::Domain> describe(const domain::DomainId& id) const;

   private:
    friend class Context;
    explicit Domains(Node& node) : _node(node) {}
    Node& _node;
  };

  /// Content-addressed objects in the node's domain, named by the SHA-256
  /// of their bytes. A write is checked at every storing replica under
  /// options.principal and options.prefix (this node and the domain's name
  /// when unset) and waits for options.ack_level; its evidence names every node
  /// and carries the ticket that outlives the call. A read is local, then
  /// the cache, then remote owners in latency order.
  ///
  /// A put that takes no hold makes no claim. Until a commit that names the object is accepted, a delete
  /// of the same object sent before the put may reach a member after it and take the copy, and a debt of a
  /// copy may be lost when the writer restarts, where the member it is owed to still has the end of the
  /// object's older claims to hear of. The commit that names the object is then refused by name, or the
  /// copies are paid back to the full count: it is never accepted silently short. Put an object that a
  /// value will name under the writer's hold (Heads::hold), and neither can happen.
  class Objects {
   public:
    /// A write's completion, with its evidence.
    using WriteDone = std::function<void(WriteEvidence)>;
    /// A read's completion, with what it found.
    using ReadDone = std::function<void(ReadResult)>;

    /// A write waits on both devices, the network and locks.
    static constexpr dannan::sched::Waits write_waits =
        dannan::sched::Waits::state_device | dannan::sched::Waits::data_device | dannan::sched::Waits::network | dannan::sched::Waits::locks;
    /// A read waits as a write does: local, the cache, then remote owners.
    static constexpr dannan::sched::Waits read_waits = write_waits;
    /// Writes `data` under its SHA-256, with no claim (see the class's words) unless options.claim is set, the
    /// deadline replacing options.deadline, and
    /// completes on `executor` with the evidence. Throws std::invalid_argument for a
    /// deadline that is not positive, and std::runtime_error for bytes larger than an extent.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void write(store::Bytes data, WriteOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, WriteDone done);
    /// The same, waited for on this thread.
    WriteEvidence write(std::span<const uint8_t> data, WriteOptions options, std::chrono::milliseconds deadline);
    /// Reads the object `id` names, the deadline replacing options.deadline, and completes
    /// on `executor` with what it found. Throws std::invalid_argument for a deadline that is
    /// not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void read(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, ReadDone done);
    /// The same, waited for on this thread.
    ReadResult read(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline);

    /// Contract version 2, Macha's forms (the maintainer, 2026-11-14). A write naming its id,
    /// which is checked against the bytes, hashed once, and which takes no hold either; throws std::runtime_error
    /// when they differ or the bytes are larger than an extent. The blocking forms
    /// run on the caller's own thread, no worker hop, and take their deadline from
    /// the options: zero is none of its own, as Macha's, admission's window and
    /// each peer's no-progress bound ending the wait. This asynchronous form completes
    /// on `executor`, its deadline options.deadline.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void write(const ObjectId& id, store::Bytes data, WriteOptions options, boost::asio::any_io_executor executor, WriteDone done);
    /// The same, blocking on the caller's own thread with no worker hop.
    WriteEvidence write(const ObjectId& id, std::span<const uint8_t> data, WriteOptions options);
    /// The writes under a writer's hold (Heads::hold, contract version 10): what a value of that space is to
    /// name is put this way. The object is the hold's before the call returns, and every holder counted in
    /// the evidence has claimed it for the hold's number before it stored the bytes, so it stays there
    /// until the commit given the hold has closed the number. A holder that found the number closed says
    /// `put_closed` in its evidence: put again under a new hold. Where no number can be given, nothing is
    /// sent: the write is lost, and this node's own entry says why. The call keeps no share of `hold`: keep
    /// it until the write has answered. Taking the hold and its number waits on the state device on this
    /// thread, the asynchronous forms included, and comes off the deadline. Each throws as the form without
    /// a hold does, and std::invalid_argument for options.claim set as well.
    void write(heads::OperationHold& hold, store::Bytes data, WriteOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
               WriteDone done);
    /// The same, waited for on this thread.
    WriteEvidence write(heads::OperationHold& hold, std::span<const uint8_t> data, WriteOptions options, std::chrono::milliseconds deadline);
    /// The same naming the id, its deadline options.deadline, which must be positive.
    void write(heads::OperationHold& hold, const ObjectId& id, store::Bytes data, WriteOptions options, boost::asio::any_io_executor executor, WriteDone done);
    /// The same, blocking on the caller's own thread with no worker hop.
    WriteEvidence write(heads::OperationHold& hold, const ObjectId& id, std::span<const uint8_t> data, WriteOptions options);
    /// Version 2's read: on the caller's own thread, its deadline options.deadline, zero
    /// being none of its own.
    ReadResult read(const ObjectId& id, ReadOptions options);
    /// Macha's filesystem forms, on the caller's own thread. put_here: durable here
    /// and returned at once, the further copies owed to prompt replication; a
    /// put() on a node that hosts no extents. put_deferred_here: written here, made
    /// durable by a wait on the evidence's ticket. Both throw std::runtime_error
    /// when the bytes are not the id's. Neither makes a claim: see the class's words.
    /// @deprecated The form with a deadline: this one has none of its own.
    bool put_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame = dannan::sched::FrameType::loader);
    /// The same ended by `deadline`, across admission here and a put elsewhere (contract
    /// version 9). False when no copy is known to have landed by then. Throws
    /// std::invalid_argument for a deadline that is not positive.
    bool put_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame, std::chrono::milliseconds deadline);
    /// See put_here: written here, made durable by a wait on the evidence's ticket
    /// (Tickets::wait). Throws std::runtime_error when the bytes are not the id's.
    /// @deprecated The form with a deadline: this one has none of its own.
    WriteEvidence put_deferred_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame = dannan::sched::FrameType::loader);
    /// The same ended by `deadline` (contract version 9), the evidence naming each copy still
    /// awaited. Throws std::invalid_argument for a deadline that is not positive.
    WriteEvidence put_deferred_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame, std::chrono::milliseconds deadline);
    /// In this node's pool or its cache. Asks no peer.
    bool locally_available(const ObjectId& id) const;
    /// Written through to this node's cache, when it has one; false is only that
    /// the cache did not take it.
    bool cache_local(const ObjectId& id, std::span<const uint8_t> data);
    /// This node has a cache to hydrate into.
    bool hydration_available() const;
    /// True once the object is here, fetching it into the cache if not. On the caller's
    /// own thread. options.deadline, when positive, bounds the fetch and the cache's write
    /// together.
    bool hydrate(const ObjectId& id, ReadOptions options = {});
    /// Made local: held and valid, else from the cache, else fetched. On the caller's own
    /// thread; true when the object is local on return.
    /// @deprecated Use the form with a deadline, or its asynchronous form, which end by the
    /// caller's deadline and name the peers given up on.
    bool ensure_local(const ObjectId& id, bool foreground = false);
    /// What making an object local came to, when it is done.
    using LocalDone = std::function<void(store::DataLocal)>;
    /// Made local by `deadline` (contract version 9), which replaces options.deadline: one
    /// time across admission, the cache, the fetch and the write here. A silent holder
    /// leaves time for the next, and not held, the peers that had not answered are named.
    /// Completes on `executor`. Throws std::invalid_argument for a deadline that is not
    /// positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void ensure_local(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, LocalDone done);
    /// The same, waited for on this thread.
    store::DataLocal ensure_local(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline);
    /// Moves when what this node can reach may have (the membership, its disks
    /// online): a write parked as unreachable retries when it does.
    uint64_t reachability_epoch() const;
    /// has() reads only this node's own state.
    static constexpr dannan::sched::Waits has_waits = dannan::sched::local_waits;
    /// This node's pool holds it: the local ground truth. Asks no peer.
    bool has(const ObjectId& id) const;
    /// The cluster's logical space and use, as Macha's statfs gives them
    /// (store::DistributedStore::logical_capacity). Waits on nothing.
    store::DistributedStore::LogicalCapacity logical_capacity() const;

    /// A copy count's completion.
    using CopiesDone = std::function<void(store::DistributedStore::CopyCount)>;
    /// A copy count asks the network and reads this node's index.
    static constexpr dannan::sched::Waits copies_waits = dannan::sched::Waits::data_device | dannan::sched::Waits::network;
    /// How many copies of `id` the nodes present hold (contract version 7): every hosting node
    /// present asked at once, the whole wait bounded by `deadline`; the count names who holds
    /// it, who did not answer, which members of its set are not present, how many copies the
    /// store keeps, and whether this node still owes copies of it, which it pays as the
    /// members come back. Completes on `executor`. Throws std::invalid_argument for a deadline
    /// that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, CopiesDone done);
    /// The same, waited for on this thread.
    store::DistributedStore::CopyCount copies(const ObjectId& id, std::chrono::milliseconds deadline);

    /// A delete's completion, with its evidence.
    using RemoveDone = std::function<void(RemoveEvidence)>;
    /// A delete waits as the store's does (store::DistributedStore::remove_waits).
    static constexpr dannan::sched::Waits remove_waits = store::DistributedStore::remove_waits;
    /// The instant delete (the maintainer, 2026-11-04 night, "Claims and space"; the
    /// message and the replica's rule are store/remove.h). Every node present
    /// checks `writer` as it checks a write, releases on each object only the
    /// claims `observed` dominates (a claim written where the caller has not
    /// seen survives, partition or not), and deletes its copy at once where no
    /// claim remains and its current inventory, published and complete, does
    /// not refer to it; it keeps it otherwise. A node publishes its inventory at
    /// the start of each collector pass, not at a commit. An inventory behind the
    /// state it describes keeps every copy, and that node's `why` says so: with
    /// an owner registered, so does a maintenance pass running, which is not
    /// waited on. The evidence names, node by node and object by object,
    /// what was removed, which claim kept a copy, what the inventory kept,
    /// which node refused the scope and why, and which could not be reached
    /// (a member of the replication set not present among them). Idempotent:
    /// asking again changes nothing more. What a delete keeps the collector
    /// frees later, once its claims go. Completes on `executor` with the delete's
    /// evidence, or at the deadline with the ids sought (sorted, unique) and `why` saying
    /// the delete may yet land. Throws std::invalid_argument for a deadline that is not
    /// positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void remove(std::vector<ObjectId> ids, contract::RetentionClock observed, WriteScope writer, std::chrono::milliseconds deadline,
                boost::asio::any_io_executor executor, RemoveDone done);
    /// The same, waited for on this thread.
    RemoveEvidence remove(std::vector<ObjectId> ids, contract::RetentionClock observed, WriteScope writer, std::chrono::milliseconds deadline);

    /// A listing's completion, with its evidence.
    using UnreferencedDone = std::function<void(UnreferencedEvidence)>;
    /// A listing waits as the store's does (store::DistributedStore::unreferenced_waits).
    static constexpr dannan::sched::Waits unreferenced_waits = store::DistributedStore::unreferenced_waits;
    /// One page of the DATA objects this node holds that nothing names and no claim holds
    /// (contract version 9), in id order with each one's size and age: what the collector will free
    /// once its grace has run, for a host that wants the space sooner and passes what it chooses to
    /// remove(). Asks no peer and deletes nothing. `query.older_than` defaults to the collector's
    /// orphan grace and is never less than its retry window; the evidence carries the age used.
    /// Refused, with `why`, unless this node's inventory is published, complete and current, as
    /// remove() reads it: a maintenance pass running refuses it too, and asking again answers. With
    /// no owner registered only objects once claimed here and since released are listed. Each page
    /// walks every id held, so ask for large pages. remove() checks claims and the inventory again
    /// but not the age: do not pass it an object being written again. Completes on `executor`, at
    /// the deadline unfinished. Throws std::invalid_argument for a deadline that is not positive.
    void unreferenced(UnreferencedQuery query, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, UnreferencedDone done);
    /// The same, waited for on this thread.
    UnreferencedEvidence unreferenced(UnreferencedQuery query, std::chrono::milliseconds deadline);

   private:
    friend class Context;
    explicit Objects(Node& node) : _node(node) {}
    Node& _node;
  };

  /// Claims: this node's durable promise, and its peers', to keep objects
  /// (requirement L12), each by causal dot. retain() claims DATA objects on
  /// up to the store's write_copies nodes that hold them, or makes CONTROL
  /// objects local, offers them and claims them on the nodes `scope` names;
  /// each claiming node checks `writer` as it checks a write. There is no
  /// release call, as in Macha: a claim goes when the owner's release
  /// horizon (ReachabilityProvider::release) no longer refers to it and its
  /// clock has observed the claim, in the node's collector, or when an
  /// instant delete (Objects::remove) whose clock has observed it names its
  /// object.
  class Claims {
   public:
    /// A claim's completion, with its evidence.
    using Done = std::function<void(ClaimEvidence)>;
    /// Which nodes a CONTROL claim is written on (store::DistributedStore::ClaimScope).
    using Scope = store::DistributedStore::ClaimScope;

    /// A claim waits on the state device, the network and locks.
    static constexpr dannan::sched::Waits retain_waits = dannan::sched::Waits::state_device | dannan::sched::Waits::network | dannan::sched::Waits::locks;
    /// Claims `ids` of class `type` under `dot`, as the class says, and completes on
    /// `executor` with the evidence: `finished` when the claim ran, or at the deadline
    /// with `why` saying it may yet land. Throws std::invalid_argument for a deadline that
    /// is not positive or a dot with no origin or sequence.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void retain(contract::RetentionClass type, std::vector<ObjectId> ids, contract::RetentionDot dot, WriteScope writer, std::chrono::milliseconds deadline,
                boost::asio::any_io_executor executor, Done done, Scope scope = Scope::everywhere);
    /// The same, waited for on this thread.
    ClaimEvidence retain(contract::RetentionClass type, std::vector<ObjectId> ids, contract::RetentionDot dot, WriteScope writer,
                         std::chrono::milliseconds deadline, Scope scope = Scope::everywhere);
    /// retained() reads only this node's own state.
    static constexpr dannan::sched::Waits retained_waits = dannan::sched::local_waits;
    /// This node holds a claim of class `type` on it.
    bool retained(contract::RetentionClass type, const ObjectId& id) const;
    /// Contract version 2, Macha's retain_data_here: claims here whichever of
    /// `ids` this node holds, on the caller's own thread, and returns the rest,
    /// sorted and unique.
    std::vector<ObjectId> retain_data_here(const std::vector<ObjectId>& ids, const contract::RetentionDot& dot);

   private:
    friend class Context;
    explicit Claims(Node& node) : _node(node) {}
    Node& _node;
  };

  /// Leases (requirement E7): acquire(scope, name) -> {holder, epoch, since}
  /// through the node's lease keeper, absence from Dannan's roster. The
  /// records live in the head space "lease", which every node opens when it
  /// starts (D5, lease::HeadLeaseRecords), merged by the lease order, so
  /// what a caller gets is cluster-wide and survives a restart. Only a node
  /// with NodeOptions::heads off holds them in its memory alone
  /// (lease::LocalLeaseRecords), seen by no other node and forgotten on restart.
  /// Every answer of acquire(), take_over() and release() says how it settled
  /// (lease::Settled, contract version 9) and names the lease it proposed, so a
  /// host decides from values, never from `why`: a name that cannot be a lease
  /// is lease::Settled::invalid, a node stopping or stopped answers
  /// lease::Settled::refused, and a claim that may yet land names the lease to
  /// ask standing() with.
  class Leases {
   public:
    /// An acquisition's completion, with what it came to.
    using Done = std::function<void(lease::Acquisition)>;
    /// A release's completion, with what it came to.
    using Released = std::function<void(lease::Release)>;

    /// The call itself takes locks; the head space's commit runs on the spaces' thread.
    static constexpr dannan::sched::Waits acquire_waits = dannan::sched::Waits::locks;
    /// Asks the node's lease keeper for the lease `name` in `scope`, `rank` passed to the
    /// keeper, and completes on `executor` with the acquisition. A released lease is taken at
    /// once. `absence`, when given, is this lease's window in place of the node's
    /// (LeaseOptions::absence; contract version 6): a holder absent that long may be taken from.
    /// Absence counts from when Dannan's roster dropped the holder, so the wait after a silent
    /// holder is Dannan's dead_after and then the window. Throws std::invalid_argument for a
    /// deadline that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void acquire(const std::string& scope, const std::string& name, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done,
                 size_t rank = 0, std::optional<std::chrono::milliseconds> absence = std::nullopt);
    /// The same, waited for on this thread.
    lease::Acquisition acquire(const std::string& scope, const std::string& name, std::chrono::milliseconds deadline, size_t rank = 0,
                               std::optional<std::chrono::milliseconds> absence = std::nullopt);
    /// Takes the lease at epoch + 1 whoever holds it, present or not, on the caller's word that
    /// the holder's work has ended (contract version 6): the old holder's standing() turns false,
    /// and the epoch fences what it still does. A majority commit, as acquire()'s. Held here
    /// already: nothing written. Completes on `executor`; throws std::invalid_argument for a
    /// deadline that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void take_over(const std::string& scope, const std::string& name, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done);
    /// The same, waited for on this thread.
    lease::Acquisition take_over(const std::string& scope, const std::string& name, std::chrono::milliseconds deadline);
    /// The holder lets the lease go (contract version 6): no holder is written at epoch + 1, so
    /// the next acquire on any node takes it at once. Refused, nothing written, unless `mine`
    /// still stands. A majority commit. Completes on `executor`; throws std::invalid_argument for
    /// a deadline that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void release(const std::string& scope, const std::string& name, const lease::Lease& mine, std::chrono::milliseconds deadline,
                 boost::asio::any_io_executor executor, Released done);
    /// The same, waited for on this thread.
    lease::Release release(const std::string& scope, const std::string& name, const lease::Lease& mine, std::chrono::milliseconds deadline);
    /// The record as this node holds it; nothing when it holds none. Waits on nothing.
    std::optional<lease::Lease> read(const std::string& scope, const std::string& name) const;
    /// Whether `mine` still stands against the record this node holds: only while the record is
    /// that very lease, this node's at its epoch and claim time (the lease keeper's rule). Waits
    /// on nothing.
    lease::Standing standing(const std::string& scope, const std::string& name, const lease::Lease& mine) const;

   private:
    friend class Context;
    explicit Leases(Node& node) : _node(node) {}
    Node& _node;
  };

  /// Head spaces (requirements H14, H20, H21): an owner's opaque state as a set of
  /// immutable commits, each named by its hash. open() names the owner's codec and
  /// merge and the policy; one every-node space is Macha's, and `replicas: N` is refused
  /// naming L2. A read is as Space's three say. mutate_delta() commits on this node
  /// alone with a change the caller declares and mutate() with what the codec's
  /// encode_delta makes of the two states; the peers are owed it.
  ///
  /// The asynchronous calls run on the spaces' thread. On a node with NodeOptions::heads
  /// off, or one stopping, they complete refused, `why` saying which; for a space not open
  /// here, `why` says so.
  class Heads {
   public:
    /// An open's completion.
    using Opened = std::function<void(SpaceOpened)>;
    /// A read's completion.
    using Read = std::function<void(HeadReadEvidence)>;
    /// A mutation's completion.
    using Committed = std::function<void(MutationEvidence)>;

    /// open(): replays locally and fetches a tree node it lacks (heads::Spaces::open_waits).
    static constexpr dannan::sched::Waits open_waits = heads::Spaces::open_waits;
    /// current() and HeadRead::current: never reads.
    static constexpr dannan::sched::Waits current_waits = heads::Space::current_waits;
    /// HeadRead::local: reads the state device once after the head set moves.
    static constexpr dannan::sched::Waits local_waits = heads::Space::local_waits;
    /// HeadRead::converged: can be a merge, whose claims check DATA presence.
    static constexpr dannan::sched::Waits converged_waits = heads::Space::converged_waits;
    /// mutate() and mutate_delta(): a commit on this node, whose claims may ask a peer.
    static constexpr dannan::sched::Waits mutate_waits = heads::Space::mutate_waits;
    /// heads(): takes locks.
    static constexpr dannan::sched::Waits heads_waits = heads::Space::heads_waits;
    /// The restored calls: a lock that a mark is written under, and clearing writes one.
    static constexpr dannan::sched::Waits restored_waits = dannan::sched::local_waits;

    /// The id a name has in this node's domain. Waits on nothing.
    heads::SpaceId id_of(std::string_view name) const;

    /// Opens the space `spec` describes on this node, replaying it, and completes on
    /// `executor` with what it came to; what Spaces::open throws becomes `why`. Throws
    /// std::invalid_argument for a deadline that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void open(heads::SpaceSpec spec, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Opened done);
    /// The same, waited for on this thread.
    SpaceOpened open(heads::SpaceSpec spec, std::chrono::milliseconds deadline);

    /// The space's current view, on the calling thread. current_waits: nothing is read,
    /// and an open space with no head decoded yet answers an empty view. Unfinished, with
    /// `why`, for a space not open here or a node with heads off.
    HeadReadEvidence current(const heads::SpaceId& space) const;
    /// Reads the space as `how` asks, on the spaces' thread, and completes on `executor`.
    /// Throws std::invalid_argument for a deadline that is not positive. The wait guard
    /// checks `work` against what `how` declares.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void read(const heads::SpaceId& space, HeadRead how, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Read done,
              dannan::sched::WorkContext work = dannan::sched::WorkContext{});
    /// The same, waited for on this thread.
    HeadReadEvidence read(const heads::SpaceId& space, HeadRead how, std::chrono::milliseconds deadline,
                          dannan::sched::WorkContext work = dannan::sched::WorkContext{});

    /// Holds, for a running reader or writer, all that the head `view` is of names, and whatever is added to
    /// the hold, until its last share goes (heads::OperationHold). None, `why` saying so, where that head
    /// stands here no longer: what it names may be going, so read again. Also none for a space not open here,
    /// a node with heads off, or one stopping. Waits on nothing. Everything put under one hold is claimed
    /// under one number of this node's (heads::OperationHold::number), which closes when the last share goes.
    /// A caller that puts nothing after its commit moves its only share into the commit, whose head then says
    /// the number closed: the members that hold what was put and not named learn it from that head, and
    /// otherwise from this node's next one.
    HoldOpened hold(const heads::SpaceId& space, const heads::SpaceView& view);

    /// Commits on this node what `mutation` makes of the state, the delta being what the
    /// codec's encode_delta makes of the two states, retrying up to `retries` times
    /// (heads::Space::mutate), and completes on `executor`. `identity`, when given, names
    /// the mutation so a caller whose deadline passed can tell whether it landed. Throws
    /// std::invalid_argument for a deadline that is not positive. A share of `hold` is kept until the
    /// commit has landed or can no longer land, whatever its caller does meanwhile and whenever it is
    /// answered: what the caller held is there for a commit that lands after its deadline.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void mutate(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                Committed done, std::optional<heads::ExternalIdentity> identity = {}, size_t retries = heads::Space::default_retries,
                dannan::sched::WorkContext work = dannan::sched::WorkContext{}, std::shared_ptr<const heads::OperationHold> hold = {});
    /// The same, waited for on this thread.
    MutationEvidence mutate(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline,
                            std::optional<heads::ExternalIdentity> identity = {}, size_t retries = heads::Space::default_retries,
                            dannan::sched::WorkContext work = dannan::sched::WorkContext{}, std::shared_ptr<const heads::OperationHold> hold = {});
    /// As mutate(), with the change the caller's mutation declares rather than one the
    /// codec derives (heads::Space::mutate_delta).
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void mutate_delta(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                      Committed done, std::optional<heads::ExternalIdentity> identity = {}, size_t retries = heads::Space::default_retries,
                      dannan::sched::WorkContext work = dannan::sched::WorkContext{}, std::shared_ptr<const heads::OperationHold> hold = {});
    /// The same, waited for on this thread.
    MutationEvidence mutate_delta(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline,
                                  std::optional<heads::ExternalIdentity> identity = {}, size_t retries = heads::Space::default_retries,
                                  dannan::sched::WorkContext work = dannan::sched::WorkContext{}, std::shared_ptr<const heads::OperationHold> hold = {});

    /// The space's heads as this node holds them, and how it stands with the peers, on the
    /// calling thread. heads_waits.
    HeadsEvidence heads(const heads::SpaceId& space) const;

    /// The change notice (D4), heads::Space::watch on this node's space: `notice` is
    /// posted to `executor`, never called inline, each time this node's committed head
    /// moves, a peer's commit arriving included. The executor must outlive the watch.
    /// Waits on nothing.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    HeadWatch watch(const heads::SpaceId& space, boost::asio::any_io_executor executor, std::function<void(heads::HeadMoved)> notice);
    /// Withdraws the watch `token` names; nothing for a space not open here. Once it returns,
    /// nothing more is delivered for the token: a notice already posted and not yet run is
    /// dropped. Never call unwatch while holding a lock the watch's notice takes. Waits as
    /// locks: for the token's notice running on another thread, never for one it is called from.
    void unwatch(const heads::SpaceId& space, uint64_t token);
    /// The keys whose entries differ between two heads this node holds, a page at a time
    /// in key order, with the owner's tree: heads::Space::changed. Reads only where the
    /// trees differ, at most until the budget's deadline. What a notice names as `before`
    /// and `after` is held here when it is told. On the calling thread; what the walk
    /// throws becomes `why`.
    template <class Value>
    HeadChanges changed(const heads::Tree<Value>& tree, const heads::SpaceId& space, const heads::HeadIdentity& before, const heads::HeadIdentity& after,
                        dannan::sched::Cursor<std::string> from, dannan::sched::Budget& budget) const {
      HeadChanges out;
      (void)with_space(space, out.why, [&](heads::Space& found) {
        try {
          out.page = found.changed(tree, before, after, from, budget);
          out.finished = true;
        } catch (const std::exception& error) {
          const std::array read{before, after};
          auto failure = found.read_failure(read, error);
          out.why = std::move(failure.why);
          out.read_again = failure.read_again;
        }
      });
      return out;
    }

    /// One key of an owner's tree-shaped space: the space's current view, or the head `at` names
    /// when given (one this node holds, a read's `at` or a notice's before or after), read
    /// through the space's own node store, which asks a peer for a node not held here. `tree` is
    /// the owner's, the one its SpaceSpec was built with; it outlives the call. Runs on the spaces'
    /// thread and completes on `executor`, never inline, by `deadline`: late, or for a space not
    /// open here, a head not held or a read that throws, it completes unfinished with `why`.
    /// Throws std::invalid_argument for a deadline that is not positive. Waits on nothing here.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    template <class Value>
    void lookup(const heads::Tree<Value>& tree, const heads::SpaceId& space, std::optional<heads::HeadIdentity> at, std::string key,
                std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::type_identity_t<std::function<void(HeadLookup<Value>)>> done) {
      auto out = std::make_shared<HeadLookup<Value>>();
      read_tree(
          space, at, deadline, std::move(executor),
          [&tree, key = std::move(key), out](const heads::Space& found, const heads::SpaceView& view, const heads::TreeNodeStore& nodes) {
            if (const auto root = tree_root(found, view); root && !key.empty()) out->value = tree.lookup(*root, key, nodes);
          },
          [out, done = std::move(done)](TreeRead read) { done(finish(std::move(read), *out)); });
    }

    /// The entries of an owner's tree whose keys start with `prefix`, after `from`, in key
    /// order: at most `operations` of them, bounded by the deadline on the node's clock, a page's
    /// `next` continuing it. At the current view or at `at`, as lookup() is, on the spaces' thread
    /// and completing on `executor`, never inline. Throws std::invalid_argument for a deadline that
    /// is not positive. Waits on nothing here.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    template <class Value>
    void list(const heads::Tree<Value>& tree, const heads::SpaceId& space, std::optional<heads::HeadIdentity> at, std::string prefix,
              dannan::sched::Cursor<std::string> from, size_t operations, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
              std::type_identity_t<std::function<void(HeadListing<Value>)>> done) {
      auto out = std::make_shared<HeadListing<Value>>();
      const auto* clock = &time_source();
      read_tree(
          space, at, deadline, std::move(executor),
          [&tree, prefix = std::move(prefix), from = std::move(from), operations, deadline, clock, out](const heads::Space& found, const heads::SpaceView& view,
                                                                                                        const heads::TreeNodeStore& nodes) {
            auto& page = out->page;
            page.next = from;
            dannan::sched::Budget budget;
            budget.operations(operations).deadline(clock->now() + deadline);
            bool stopped = false;
            if (const auto root = tree_root(found, view)) {
              std::string start(prefix);
              if (from.after && *from.after >= start) start = *from.after + std::string(1, '\0');
              tree.walk_from(*root, nodes, start, [&](typename heads::Tree<Value>::Item&& item) {
                if (!item.first.starts_with(prefix)) return false;
                if (const auto stop = budget.must_stop(clock->now())) {
                  page.stopped = *stop;
                  stopped = true;
                  return false;
                }
                if (!budget.take_operation()) {
                  page.stopped = dannan::sched::Stop::budget;
                  stopped = true;
                  return false;
                }
                page.next.after = item.first;
                page.items.push_back(std::move(item));
                return true;
              });
            }
            if (!stopped) {
              page.next = {};
              page.stopped = dannan::sched::Stop::end;
            }
          },
          [out, done = std::move(done)](TreeRead read) { done(finish(std::move(read), *out)); });
    }

    /// Whether this node is caught up with its peers in `space` (contract version 5), posted to
    /// `executor`, never inline, by `deadline`. heads::Freshness::table answers from what the peers
    /// last reported, asking only those marked stale since, so with none stale it answers without
    /// the network. heads::Freshness::fresh asks every holder at the call and promises read after
    /// write across nodes: any head a majority of the holders accepted before the call is covered
    /// here, or the answer is false at the deadline. A fresh query waits, by its deadline, for this
    /// node to catch up. Fresh queries made together share each peer's next refresh: a storm of them
    /// within one round trip asks a peer at most twice, and one over k round trips at most k + 1. A space not open on this node answers not finished and not
    /// caught up, with a why; a node-local space, which has no peers, answers caught up. Throws
    /// std::invalid_argument for a deadline that is not positive. Waits on nothing here.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void caught_up(const heads::SpaceId& space, heads::Freshness freshness, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                   std::function<void(CaughtUp)> done);
    /// Posts to `executor`, never inline, where the space stands once its holders have been asked,
    /// then each time `caught_up` changes, either way. While any watch stands the peers' heads are
    /// kept, refreshed by their notices and adverts, so a table query answers at once. The executor
    /// must outlive the watch. Waits on nothing.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    CaughtUpWatch watch_caught_up(const heads::SpaceId& space, boost::asio::any_io_executor executor, std::function<void(CaughtUp)> notice);
    /// Withdraws the watch `token` names; nothing for a space not open here. Once it returns,
    /// nothing more is delivered for the token: a notice already posted and not yet run is
    /// dropped. Never call unwatch while holding a lock the watch's notice takes. Waits as
    /// locks: for the token's notice running on another thread, never for one it is called from.
    void unwatch_caught_up(const heads::SpaceId& space, uint64_t token);

    /// Whether the space's files on this node are an older copy put back (contract version 9). After
    /// one, commits bear a new author, so none is lost; what the host itself numbers on this node
    /// may have been given out before and is the host's to check. A restore that the files do not
    /// show is found when a peer's head is taken, so an answer with no peer compared can still
    /// change: a host watches first, then asks. A mark outlives a restart and stands until
    /// clear_restored(). A node-local space has no peer to compare. restored_waits.
    Restored restored(const heads::SpaceId& space) const;
    /// Posts each restore found from here on to `executor`, in order and never inline, once its mark
    /// is kept. Only peers' heads find one after the open; one found by the files is there to be
    /// read by restored(). The executor must outlive the watch. restored_waits.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    RestoredWatch watch_restored(const heads::SpaceId& space, boost::asio::any_io_executor executor, std::function<void(heads::RestoreMark)> notice);
    /// Withdraws the watch `token` names; nothing for a space not open here. Nothing is posted for
    /// the token after it returns. restored_waits.
    void unwatch_restored(const heads::SpaceId& space, uint64_t token);
    /// Forgets the mark `id` names, durably, once the host has done what it must; false for a mark
    /// that is not here or a space not open. Throws where the disk refuses. restored_waits.
    bool clear_restored(const heads::SpaceId& space, const std::array<uint8_t, 16>& id);

   private:
    friend class Context;
    explicit Heads(Node& node) : _node(node) {}
    // How a read of an owner's tree ended, for lookup() and list(): what they filled is theirs.
    struct TreeRead {
      bool finished = false;
      heads::HeadIdentity at;
      heads::ViewFrom from = heads::ViewFrom::held;
      std::string why;
      bool read_again = false;
    };
    // Runs `read` on the spaces' thread at `at` or the current view, through the space's node
    // store, and answers `done` on `executor` (never inline) by `deadline`.
    void read_tree(const heads::SpaceId& space, std::optional<heads::HeadIdentity> at, std::chrono::milliseconds deadline,
                   boost::asio::any_io_executor executor, std::function<void(const heads::Space&, const heads::SpaceView&, const heads::TreeNodeStore&)> read,
                   std::function<void(TreeRead)> done);
    // The tree root a view's head names; none for a head with no tree.
    static std::optional<ObjectId> tree_root(const heads::Space& space, const heads::SpaceView& view);
    // The node's clock, which a list's budget runs on.
    const dannan::contract::TimeSource& time_source() const;
    // A read's result: what the read filled when it finished (the read ran before the answer
    // was posted), a fresh one with `why` when not (a late read may still be running).
    template <class Result>
    static Result finish(TreeRead read, Result& filled) {
      if (!read.finished) {
        Result out;
        out.why = std::move(read.why);
        out.read_again = read.read_again;
        return out;
      }
      Result out = std::move(filled);
      out.finished = true;
      out.at = read.at;
      out.from = read.from;
      return out;
    }
    // This node's open space, or none with `why` saying so. Only under the node's alive guard.
    heads::Space* find(const heads::SpaceId& space, std::string& why) const;
    // Runs `use` on this node's open space under the alive guard (node.h): false, with `why`
    // saying so, for a node not open or a space not open here.
    bool with_space(const heads::SpaceId& space, std::string& why, const std::function<void(heads::Space&)>& use) const;
    void commit(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                Committed done, std::optional<heads::ExternalIdentity> identity, size_t retries, dannan::sched::WorkContext work,
                std::shared_ptr<const heads::OperationHold> hold, bool supplied);
    Node& _node;
  };

  /// The register map (D6, TODO/2026-11-20-register-map.md): Dagda's own owner of a head
  /// space, so a hosted system opens one rather than writing a codec, a merge and a mutation.
  /// A key maps to a register ordered by (stamp, node id), the greater winning per key. A space
  /// opened with StampKind::hlc (the default here) stamps by this node's hybrid clock and
  /// admits a peer's head by its highest stamp; RegisterOptions::hlc is filled with the node's
  /// clock. Watches are heads().watch on the space's id. Every call has a deadline and posts to
  /// the caller's executor; the forms without one wait for it.
  ///
  /// Every call but open() needs the space opened on this node through registers(); for one
  /// that was not, it completes unfinished, `why` saying so. The work runs on the spaces'
  /// thread, refused as Heads' calls are on a node with heads off or stopping.
  class Registers {
   public:
    /// An open's completion.
    using Opened = std::function<void(SpaceOpened)>;
    /// A commit's completion.
    using Committed = std::function<void(RegisterEvidence)>;
    /// A get's completion.
    using Read = std::function<void(RegisterRead)>;
    /// A list's completion.
    using Listed = std::function<void(RegisterList)>;
    /// A change read's completion.
    using Changed = std::function<void(RegisterChanges)>;

    /// The options a hosted system opens a register space with: HLC stamps by default.
    static heads::RegisterOptions defaults();

    /// Opens or joins `name`; a head recording other options is refused, saying so. Options
    /// the register map will not take complete refused with its reason; the map is kept
    /// for the space before the open lands, and the first options a space was opened with
    /// here stay its map's. Throws std::invalid_argument for a deadline that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void open(std::string name, heads::RegisterOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Opened done);
    /// The same, waited for on this thread.
    SpaceOpened open(std::string name, heads::RegisterOptions options, std::chrono::milliseconds deadline);

    /// The ops in one commit, all or nothing (Heads::mutate_waits). A conditional op refused
    /// on this node's view commits nothing and fills RegisterEvidence::conflict and `found`.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void commit(const heads::SpaceId& space, std::vector<heads::RegisterOp> ops, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                Committed done);
    /// The same, waited for on this thread.
    RegisterEvidence commit(const heads::SpaceId& space, std::vector<heads::RegisterOp> ops, std::chrono::milliseconds deadline);

    /// The reform (heads::RegisterMap::reform): makes a later-write-wins space keep-both, by name,
    /// never by default. Refused, filling `form_not_read`, while a member has not said it reads
    /// the form; refused with `mutation.why` on a head already keep-both.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void reform(const heads::SpaceId& space, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Committed done);
    /// The same, waited for on this thread.
    RegisterEvidence reform(const heads::SpaceId& space, std::chrono::milliseconds deadline);

    /// At the space's current view (Space::entries_waits): get answers none for a tombstone or an
    /// expired register, get_register a tombstone with its flag. A space with no head
    /// decoded here yet answers unfinished, saying so.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void get(const heads::SpaceId& space, std::string key, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Read done);
    /// The same, waited for on this thread.
    RegisterRead get(const heads::SpaceId& space, std::string key, std::chrono::milliseconds deadline);
    /// As get(), answering a tombstone with its flag rather than none.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void get_register(const heads::SpaceId& space, std::string key, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Read done);
    /// The same, waited for on this thread.
    RegisterRead get_register(const heads::SpaceId& space, std::string key, std::chrono::milliseconds deadline);
    /// Live registers under `prefix` after `from`, one budget operation per key visited, at
    /// most `operations` of them, the walk also bounded by the deadline. A tombstone above a
    /// live sibling is listed with its flag and siblings (RegisterMap::list), so a load sees
    /// the conflict that changed() would carry.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void list(const heads::SpaceId& space, std::string prefix, dannan::sched::Cursor<std::string> from, size_t operations, std::chrono::milliseconds deadline,
              boost::asio::any_io_executor executor, Listed done);
    /// The same, waited for on this thread.
    RegisterList list(const heads::SpaceId& space, std::string prefix, dannan::sched::Cursor<std::string> from, size_t operations,
                      std::chrono::milliseconds deadline);
    /// The same reads at a named head this node holds (a read's `at`, a notice's before or
    /// after) rather than the current view: a host loads at one head and pages on at it while
    /// the space moves. A head not held here answers unfinished, saying so (Space::view_of).
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void get_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string key, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                Read done);
    /// The same, waited for on this thread.
    RegisterRead get_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string key, std::chrono::milliseconds deadline);
    /// get_register() at a named head, as get_at().
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void get_register_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string key, std::chrono::milliseconds deadline,
                         boost::asio::any_io_executor executor, Read done);
    /// The same, waited for on this thread.
    RegisterRead get_register_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string key, std::chrono::milliseconds deadline);
    /// list() at a named head, as get_at().
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void list_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string prefix, dannan::sched::Cursor<std::string> from, size_t operations,
                 std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Listed done);
    /// The same, waited for on this thread.
    RegisterList list_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string prefix, dannan::sched::Cursor<std::string> from, size_t operations,
                         std::chrono::milliseconds deadline);
    /// The keys under `prefix` whose registers differ between two heads this node holds (a
    /// notice's before and after), over the tree's diff, so it costs the change. Paged as
    /// list() is: after `from`, at most `operations`, bounded by the deadline.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void changed(const heads::SpaceId& space, heads::HeadIdentity before, heads::HeadIdentity after, std::string prefix,
                 dannan::sched::Cursor<std::string> from, size_t operations, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                 Changed done);
    /// The same, waited for on this thread.
    RegisterChanges changed(const heads::SpaceId& space, heads::HeadIdentity before, heads::HeadIdentity after, std::string prefix,
                            dannan::sched::Cursor<std::string> from, size_t operations, std::chrono::milliseconds deadline);

    /// The expiry clock, wall nanoseconds: what an owner computes time left against. The
    /// node's wall clock in milliseconds, scaled to nanoseconds. Waits on nothing.
    int64_t now() const noexcept;

   private:
    friend class Context;
    Registers(Node& node, heads::RegisterSpaces& spaces) : _node(node), _spaces(spaces) {}
    // A register commit's work, shared by commit() and reform(): `factory` builds the mutation
    // from the space's map, filling `written`; `delta` commits it as mutate_delta, else whole.
    using Build = std::function<heads::MutationFactory(const heads::RegisterMap&, std::shared_ptr<heads::RegisterWritten>)>;
    void run(const heads::SpaceId& space, Build factory, bool delta, const char* origin, std::chrono::milliseconds deadline,
             boost::asio::any_io_executor executor, Committed done);
    // The map `space` was opened with here, or none with `why` saying so.
    std::shared_ptr<const heads::RegisterMap> map_of(const heads::SpaceId& space, std::string& why) const;
    Node& _node;
    // The node's register spaces and their maps, which its collector reads too.
    heads::RegisterSpaces& _spaces;
  };

  /// A write's ticket, after the write has returned: status() waits on
  /// nothing (nothing for a ticket forgotten); wait() completes when it
  /// settles, wait_complete() when no member is pending at all, each at the
  /// latest at the deadline, with the evidence as it then stands (nothing
  /// for a ticket forgotten).
  class Tickets {
   public:
    /// A wait's completion: the evidence as it stands, nothing for a ticket forgotten.
    using Done = std::function<void(std::optional<WriteEvidence>)>;

    /// status() waits on nothing.
    static constexpr dannan::sched::Waits status_waits = dannan::sched::Waits::none;
    /// wait() and wait_complete() wait on the DATA devices and the network.
    static constexpr dannan::sched::Waits wait_waits = dannan::sched::Waits::data_device | dannan::sched::Waits::network;
    /// The ticket's evidence as it stands now; nothing for a ticket forgotten.
    std::optional<WriteEvidence> status(Ticket ticket) const;
    /// Completes on `executor` when the ticket settles, or at the deadline with the evidence
    /// as it then stands. Throws std::invalid_argument for a deadline that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void wait(Ticket ticket, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done);
    /// The same, waited for on this thread.
    std::optional<WriteEvidence> wait(Ticket ticket, std::chrono::milliseconds deadline);
    /// As wait(), completing only when no member is pending at all.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void wait_complete(Ticket ticket, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done);
    /// The same, waited for on this thread.
    std::optional<WriteEvidence> wait_complete(Ticket ticket, std::chrono::milliseconds deadline);
    /// A many-ticket wait's completion: the evidence in the order asked.
    using ManyDone = std::function<void(std::vector<WriteEvidence>)>;
    /// Contract version 2: one wait over many tickets (a publication's extents),
    /// one barrier a place whichever tickets name it; the evidence in the order
    /// asked, a forgotten ticket's empty. Completes on `executor`. Throws
    /// std::invalid_argument for a deadline that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void wait(std::vector<Ticket> tickets, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, ManyDone done);
    /// The same, blocking on the caller's own thread through the store's own blocking wait.
    std::vector<WriteEvidence> wait(const std::vector<Ticket>& tickets, std::chrono::milliseconds deadline);

   private:
    friend class Context;
    explicit Tickets(Node& node) : _node(node) {}
    Node& _node;
  };

  /// CONTROL objects (a head space's nodes, Macha's catalogue and metadata trees)
  /// on this node's control store, outside DATA credit (law 1). Contract version 2,
  /// Macha's bare forms: none claims anything; a claim is Claims::retain(control).
  /// Each blocks on the caller's own thread.
  class Control {
   public:
    /// has(), get() and put() read and write only this node's own state.
    static constexpr dannan::sched::Waits local_waits = dannan::sched::local_waits;
    /// ensure_local() and offer() may ask peers.
    static constexpr dannan::sched::Waits fetch_waits = dannan::sched::Waits::state_device | dannan::sched::Waits::network | dannan::sched::Waits::locks;
    /// Held here: the control store only, no peer asked.
    bool has(const ObjectId& id) const;
    /// Opened and checked against its id; nothing when not held here.
    std::optional<store::Bytes> get(const ObjectId& id) const;
    /// Durable here before it returns; nothing offered, nothing claimed. Throws
    /// std::runtime_error when the bytes are not the id's. False when this node's
    /// store could not take it. An object this node's claims know, held or released, is
    /// recorded as put again, and waits the whole deletion grace from now. Until a commit names
    /// it, a delete sent before this put may still take it (Objects, on a put with no hold).
    bool put(const ObjectId& id, std::span<const uint8_t> data);
    /// The same under a writer's hold (contract version 10): the object is the hold's, and this node claims
    /// it for the hold's number before the bytes, so it stays here until the commit given the hold has closed
    /// the number. Waits for a delete that has the object, until `deadline`. Throws std::invalid_argument for
    /// a deadline that is not positive, and std::runtime_error when the bytes are not the id's or the claim
    /// cannot be written.
    ControlPut put(heads::OperationHold& hold, const ObjectId& id, std::span<const uint8_t> data, std::chrono::milliseconds deadline);
    /// Made local from a peer that holds it, verified by its id; true at once when
    /// held here, false when no peer could supply it.
    /// @deprecated Since contract version 9: use ensure_local(id, deadline) or its
    /// asynchronous form, which end by the caller's deadline and name the peers given up on.
    bool ensure_local(const ObjectId& id);
    /// A fetch's completion.
    using LocalDone = std::function<void(store::ControlLocal)>;
    /// Made local by `deadline` (contract version 9): every present peer asked at once, the
    /// first copy that checks against its id kept, the work ended by the deadline. Held
    /// here already, it answers held with no peer asked. The result names the peers asked
    /// and those given up on. Completes on `executor`, never inline. Throws
    /// std::invalid_argument for a deadline that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void ensure_local(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, LocalDone done);
    /// The same, waited for on this thread.
    store::ControlLocal ensure_local(const ObjectId& id, std::chrono::milliseconds deadline);
    /// Offered to every active node that lacks them, writing no claim: only when
    /// every one is held here. The result says what the offer came to. From contract
    /// version 8, an offer that reaches fewer than every node known owes the rest,
    /// durably, and pays it as they return; so does Claims::retain(control) that
    /// claims on fewer nodes than its scope seeks, under the same dot. Bounded by the
    /// store's control_call and metadata_call together, every node asked at once.
    /// Every node known here means every one not retired (dannan::Nodes::retire), and every
    /// member Dannan has forgotten for its long absence.
    /// @deprecated Since contract version 9: use offer(ids, deadline) or its asynchronous
    /// form, which end by the caller's deadline and name the nodes given up on.
    store::ControlOffer offer(const std::vector<ObjectId>& ids);
    /// An offer's completion.
    using OfferDone = std::function<void(store::ControlOffer)>;
    /// The offer bounded by the caller (contract version 9): every node present asked
    /// at once, the whole offer ended by `deadline`. The result names each node known
    /// that does not hold every object afterwards, the present ones given up on in
    /// `given_up`, the rest in `absent`; all of them are owed. Completes on `executor`,
    /// never inline. A node that is not open offers nothing and answers `held_by` 0, naming
    /// no one. Throws std::invalid_argument for a deadline that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void offer(const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, OfferDone done);
    /// The same, waited for on this thread.
    store::ControlOffer offer(const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline);
    /// The offer under a writer's hold (contract version 10): every node counted in `held_by` has first claimed
    /// every object for the hold's number. `put_closed` says that a node had closed it: put again under a new
    /// hold. Where no number can be given nothing is offered and `why` says so. The call keeps no share of
    /// `hold`: keep it until the offer has answered. Taking the hold and its number waits on the state
    /// device on this thread, and comes off the deadline. Otherwise as offer(ids, deadline).
    void offer(heads::OperationHold& hold, const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
               OfferDone done);
    /// The same, waited for on this thread.
    store::ControlOffer offer(heads::OperationHold& hold, const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline);

    /// A CONTROL copy count's completion.
    using CopiesDone = std::function<void(store::DistributedStore::CopyCount)>;
    /// A CONTROL copy count asks the network and reads this node's control store.
    static constexpr dannan::sched::Waits copies_waits = dannan::sched::Waits::state_device | dannan::sched::Waits::network;
    /// How many nodes hold the CONTROL object `id` (contract version 8): every node present
    /// asked at once, the whole wait bounded by `deadline`. `wanted` is every node known,
    /// as offer(ids) says (an offer reaches each); the count names who holds it, who did not answer, which
    /// nodes known are not present, and whether this node still owes CONTROL copies of it.
    /// Completes on `executor`, never inline. Throws std::invalid_argument for a deadline
    /// that is not positive.
    /// The executor must outlive stop(): calls in flight at stop are answered on it.
    void copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, CopiesDone done);
    /// The same, waited for on this thread.
    store::DistributedStore::CopyCount copies(const ObjectId& id, std::chrono::milliseconds deadline);

   private:
    friend class Context;
    explicit Control(Node& node) : _node(node) {}
    Node& _node;
  };

  /// This node's DATA devices, for an owner's own disk I/O (reads and writes of
  /// files it keeps on them): the same credit and device reserve the store's work takes, and
  /// the pool's service monitor. Contract version 2.
  class Devices {
   public:
    /// admit_data() takes locks while it waits for credit and a slot.
    static constexpr dannan::sched::Waits admit_waits = dannan::sched::Waits::locks;
    /// DATA credit, then a device slot, for `bytes` of `frame` work, held by the
    /// returned admission across one device operation, never across a peer's
    /// answer. `wait`: none runs under the arbiter's no-progress window; zero tries
    /// once. Nothing when refused, cancelled or stopping. `cancelled`, when given, is
    /// co-owned for the whole wait. Blocks the caller's own thread. Throws
    /// std::invalid_argument for the control frame (law 1). An admission may be held
    /// past Node::stop(), which refuses any still waiting; it must be dropped before the
    /// node is destroyed.
    std::optional<store::DataAdmission> admit_data(dannan::sched::FrameType frame, uint64_t bytes, std::optional<std::chrono::milliseconds> wait,
                                                   std::shared_ptr<std::atomic_bool> cancelled = {});
    /// One completed DATA read or write of the owner's on these devices: feeds
    /// the pressure signal deferrable work stands aside for. Waits on nothing.
    void note_io(std::chrono::nanoseconds elapsed, uint64_t bytes) noexcept;
    /// The service monitor's pressure signal: deferrable work should stand aside. Waits on nothing.
    bool pressured() const noexcept;
    /// The service monitor's current sample of the devices' service. Waits on nothing.
    store::DiskServiceSample sample() const noexcept;

   private:
    friend class Context;
    explicit Devices(Node& node) : _node(node) {}
    Node& _node;
  };

  /// When work of each class was last present here, on the one clock the store,
  /// repair, the local stages and DATA admission read (contract version 2). The
  /// store notes its own object work; a hosted system notes what only it sees, as
  /// Macha's HTTP server notes every API request and every response body still
  /// draining as a viewer present (Macha's law 2). Lock-free; waits on nothing;
  /// safe from any thread.
  class Activity {
   public:
    /// Every call waits on nothing.
    static constexpr dannan::sched::Waits waits = dannan::sched::Waits::none;
    /// A class present now, with no bytes: a request.
    void note(dannan::sched::WorkClass work);
    /// Bytes a frame class moved, and its class present.
    void note(dannan::sched::FrameType frame, uint64_t bytes);
    /// How long since the class was last present; 24 h when it has never been.
    std::chrono::milliseconds idle_for(dannan::sched::WorkClass work) const;
    /// The bytes since the last take, for foreground, read-ahead and loader.
    uint64_t take_bytes(dannan::sched::FrameType frame);

   private:
    friend class Context;
    explicit Activity(Node& node) : _node(node) {}
    Node& _node;
  };

  /// Made by the node, for the node's life, over the node's register spaces. `node` and
  /// `register_spaces` must outlive the Context.
  Context(Node& node, heads::RegisterSpaces& register_spaces);
  /// Not copyable: there is one per node.
  Context(const Context&) = delete;
  /// Not copyable: there is one per node.
  Context& operator=(const Context&) = delete;

  /// The contract version this library serves, context_version. Waits on nothing.
  uint32_t version() const noexcept;
  /// Whether a hosted system built against `built_against` (its
  /// dagda::context_version) is served, with the reason when not. Waits on
  /// nothing.
  VersionCheck check_version(uint32_t built_against) const noexcept;
  /// As check_version, throwing ContextVersionMismatch with the reason.
  void require_version(uint32_t built_against) const;

  /// Whether the node's state directory is an older copy put back (contract version 9), with
  /// NodeOptions::heads off too. Told by its files alone, at the start: it has no author, no peer is
  /// compared, and own_unchecked is its best answer. Takes a lock a mark is written under.
  Restored state_restored() const;
  /// Forgets a mark of the state directory's, as Heads::clear_restored() does a space's.
  bool clear_state_restored(const std::array<uint8_t, 16>& id);

  /// The domains this node holds.
  Domains& domains() noexcept { return _domains; }
  /// Content-addressed objects.
  Objects& objects() noexcept { return _objects; }
  /// Claims on objects.
  Claims& claims() noexcept { return _claims; }
  /// Leases.
  Leases& leases() noexcept { return _leases; }
  /// Head spaces.
  Heads& heads() noexcept { return _heads; }
  /// Register maps over head spaces (contract version 3).
  Registers& registers() noexcept { return _registers; }
  /// Write tickets.
  Tickets& tickets() noexcept { return _tickets; }
  /// The work-presence clock (contract version 2).
  Activity& activity() noexcept { return _activity; }
  /// CONTROL objects on this node's control store (contract version 2).
  Control& control() noexcept { return _control; }
  /// This node's DATA devices (contract version 2).
  Devices& devices() noexcept { return _devices; }

 private:
  Node& _node;
  Domains _domains;
  Objects _objects;
  Claims _claims;
  Leases _leases;
  Heads _heads;
  Registers _registers;
  Tickets _tickets;
  Activity _activity;
  Control _control;
  Devices _devices;
};

}  // namespace dagda
