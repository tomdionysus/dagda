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
#include <optional>
#include <string>
#include <vector>

#include "dagda/context.h"

// Version 10 of the contract, declared before it is served: what the cluster design
// (draft 4f, 2026-12-26) asks of the store for its stable parts. A hosted system
// writes its fakes against these declarations now; each noun is turned on by a step
// of the build and reported as it lands, and context_version moves to 10 when the
// last of them is served. Until then nothing here is implemented, and a name may
// still change by agreement with the hosts.
//
// The rules of context.h hold: every operation takes a deadline and the caller's
// executor and posts its completion there, never inline; a read that finds nothing
// succeeds with an empty value; nothing that happened on more than one node is a
// bare boolean. The blocking forms are waits on these and follow with each noun.
//
// A refusal is by name. The names are the design's (section 5) and their one list is
// Dannan's: `dannan::cluster::Reason`, `Refusal`, `Absence` and `Marks`, in
// dannan/cluster/reason.h. `Refusal` and `Absence` below are shaped as Dannan's and
// are replaced by them, by `using`, when this library is built on a Dannan that
// carries that header; `Refusal::reason` holds what `reason_name()` gives.
namespace dagda::v10 {

/// The contract version these declarations become.
inline constexpr uint32_t context_version_cluster = 10;

/// A node's identity, Dannan's.
using NodeId = dannan::identity::NodeId;

/// Why an operation did not happen. Empty `reason`: it happened.
struct DAGDA_EXPORT Refusal {
  std::string reason;                      ///< The reason's name as the design spells it; empty when not refused.
  std::string names;                       ///< What the reason names: the set, domain, change or capability. Empty otherwise.
  std::chrono::milliseconds time_left{0};  ///< For `lease_wait`, the time left; otherwise zero.
  /// Whether the operation was refused.
  bool refused() const noexcept { return !reason.empty(); }
};

/// What a read found where it found no value and was not refused.
enum class Absence : uint8_t {
  none = 0,            ///< A value, or plainly nothing.
  copies_unreachable,  ///< No copy is in reach now; the value may exist. Ask again; never "not found".
  named_and_gone       ///< Named, and collected: a reference names it and no member holds it.
};

// Object classes (design 4.1; ruled in round twenty-nine). One domain has a small
// fixed set of classes named at its birth. A write and a reference name the class.

/// One class of a domain's objects.
struct DAGDA_EXPORT ObjectClass {
  std::string name;        ///< Unique in its domain, fixed at the domain's birth.
  uint32_t copies = 3;     ///< Copies kept of each object: what repair restores.
  uint32_t spread = 2;     ///< Copies a write seeks before it answers; a shortfall is reported, never refused.
  std::string capability;  ///< The capability a node needs to hold the class; empty, any storing node.
};

/// What a released store keeps apart, read from where an object lies.
enum class StoredKind : uint8_t {
  data,    ///< Objects of the DATA pool, placed on the copy count.
  control  ///< CONTROL objects, offered to every node.
};

/// At a founding over old stores: the class each stored kind becomes for a domain.
struct DAGDA_EXPORT ClassOfKind {
  StoredKind kind = StoredKind::data;  ///< The kind as the store holds it.
  std::string object_class;            ///< The class its objects take.
};

// Write level and evidence (design 3.4).

/// When a write answers.
enum class WriteLevel : uint8_t {
  one_node,  ///< When this node holds the object durably; the class's other copies are owed.
  spread     ///< When the class's spread holds, or at the deadline with what was reached.
};

/// How a write of version 10 is made, beside WriteOptions.
struct DAGDA_EXPORT ClassedWrite {
  std::string object_class;               ///< The class written; empty, the domain's first class.
  WriteLevel level = WriteLevel::spread;  ///< When the write answers.
  WriteOptions options;                   ///< Deadline, frame, cancellation and scope, as before.
};

/// What a write reached, beside WriteEvidence.
struct DAGDA_EXPORT SpreadEvidence {
  Refusal refused;               ///< Set only when the write could not happen at all, never for a shortfall.
  WriteEvidence write;           ///< Each node's part, as before.
  std::string object_class;      ///< The class it was written under.
  uint32_t spread_sought = 0;    ///< The class's spread when the write was made.
  uint32_t spread_reached = 0;   ///< Copies durably held when the write answered.
  bool here = false;             ///< This node holds one of them.
  bool short_of_spread = false;  ///< Fewer than sought: a report. The rest is owed to repair.
  std::vector<NodeId> holders;   ///< The nodes that hold a copy.
};

// The object read's four answers (design 5).

/// A read's evidence. The four answers: found; not found and `Absence::none`, which is final (every
/// member answered or was retired, and none holds or names it); `copies_unreachable`; `named_and_gone`.
struct DAGDA_EXPORT ObjectRead {
  Refusal refused;                  ///< Why the read could not happen at all.
  bool found = false;               ///< The bytes are in `result`.
  Absence absence = Absence::none;  ///< When not found: what more is known.
  ReadResult result;                ///< The bytes and their source, when found.
  std::vector<NodeId> unheard;      ///< For `copies_unreachable`, the members not heard.
  bool handover = false;            ///< Answered under a hand-over: `brought` may yet change it.
};

// The catalogue of domains (design 4.1): one a storing system, many domains a node.

/// What a domain is made with; fixed at its birth save the classes' settings.
struct DAGDA_EXPORT DomainSettings {
  std::string name;                  ///< The name its writes are scoped under by default.
  std::vector<ObjectClass> classes;  ///< Its object classes; at least one.
  /// The sets its own directory is spread over; never changes. The directory holds one entry for each
  /// decided space of the domain and its classes' settings: no object, no byte, no merged space. It caps
  /// nothing, a set holding any number of entries; one suits a domain of few decided spaces.
  uint32_t directory_slots = 1;
  uint32_t directory_copies = 3;  ///< That directory's wanted replica count.
};

/// Where a domain's entry stands, as this node knows it.
enum class DomainState : uint8_t {
  no_entry,  ///< The catalogue holds none: never made, or ended and since gone. Never "does not exist".
  to_be,     ///< Made on this node or a peer in reach; its entry is not yet decided. Merged writes are taken.
  decided,   ///< Its entry is decided.
  ended      ///< Its end is decided: it takes nothing and answers nothing.
};

/// A domain as the catalogue answers it.
struct DAGDA_EXPORT DomainEntry {
  domain::DomainId id{};                      ///< Its random identity, drawn once by its maker.
  DomainSettings settings;                    ///< What it was made with.
  DomainState state = DomainState::no_entry;  ///< Where its entry stands.
  std::optional<NodeId> bringer;              ///< For a brought domain decided by its host, the node that brought it.
};

/// What making, looking up or ending a domain answered.
struct DAGDA_EXPORT DomainAnswer {
  Refusal refused;    ///< `no_majority` for an end while cut off; `domain_ended` for deciding an ended one.
  DomainEntry entry;  ///< The entry as it stands after the call.
};

/// The catalogue of one storing system's domains.
class DAGDA_EXPORT Catalogue {
 public:
  using Done = std::function<void(DomainAnswer)>;  ///< A call's completion.
  /// Destroying it withdraws nothing; a watch is withdrawn by unwatch.
  virtual ~Catalogue() = default;
  /// Makes a domain. Answers at once with its identity, `to_be`, on a node cut off or not: no round trip.
  /// The decided entry follows unchanged when a deciding half of the catalogue's set is in reach.
  /// Waits on this node's durable write only. Thread-safe.
  virtual void make(DomainSettings settings, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done) = 0;
  /// Looks a domain up in this node's copy of the catalogue. Waits on nothing. Thread-safe.
  virtual DomainEntry look(const domain::DomainId& id) const = 0;
  /// The domains this node knows, decided or to be. Waits on nothing. Thread-safe.
  virtual std::vector<DomainEntry> list() const = 0;
  /// Ends a domain: decided, so refused `no_majority` while cut off. Its bytes are freed when every
  /// member has read the end or was retired. Waits on a deciding half. Thread-safe.
  virtual void end(const domain::DomainId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done) = 0;
  /// Called on `executor` when a domain's entry changes state on this node; returns a token for unwatch.
  virtual uint64_t watch(boost::asio::any_io_executor executor, std::function<void(DomainEntry)> notice) = 0;
  /// Withdraws a watch; waits for a notice in flight. Thread-safe.
  virtual void unwatch(uint64_t token) = 0;
};

// Late data, hand-over and a brought domain (design 3.9, 4.1, 4.9). Nothing is merged
// blind and nothing is dropped unasked: the host is handed it and answers.

/// Why data was handed to the host and not merged.
enum class LateWhy : uint8_t {
  below_frontier,  ///< A write the cluster may have deleted past: the space's dropped frontier covers it.
  after_end,       ///< Held here and not seen by the cluster when its space or domain ended.
  brought,         ///< Brought by a former or returning member whose old spaces were set aside.
  no_entry,        ///< Of a domain the catalogue does not know (see `LateData::may_have_ended`).
  options_differ   ///< Written under settings that lost to another side's.
};

/// One batch of late data, kept on this node until the host answers or an operator ends it.
struct DAGDA_EXPORT LateData {
  uint64_t token = 0;                   ///< Names the batch in `LateDataPort::answer`.
  LateWhy why = LateWhy::brought;       ///< Why it was not merged.
  domain::DomainId domain{};            ///< The domain it belongs to.
  std::optional<heads::SpaceId> space;  ///< The space, when it is one space's.
  std::vector<ObjectId> named;          ///< Objects its writes name, kept with it.
  bool entry_known_decided = false;     ///< For `no_entry`: this node had seen the entry decided. Evidence, not a verdict.
  bool catalogue_set_lost = false;      ///< For `no_entry`: the catalogue's set was re-formed with a loss.
  bool may_have_ended = false;          ///< For `no_entry`: the domain may have been ended and its end since gone.
};

/// The host's answer to a batch.
enum class LateAnswer : uint8_t {
  take,          ///< The host has read it and written what it wants anew; the batch goes.
  drop,          ///< The batch goes unread.
  decide_entry,  ///< For `no_entry`: decide the domain's entry as its maker fixed it, under its identity.
  end_domain     ///< For `no_entry`: end it; its data is the host's to take first.
};

/// What the cluster knows of a brought write it does not hold.
enum class BroughtStanding : uint8_t {
  none = 0,          ///< Nothing was brought, or the cluster holds the same write.
  unseen,            ///< The cluster never saw it: written only on the bringer's side.
  seen_and_removed,  ///< The cluster saw it and has removed it since.
  below_frontier     ///< It lies below the space's dropped frontier: removed and forgotten, or never seen; it cannot be told.
};

/// What a hand-over read found: both sides, for the host to choose.
struct DAGDA_EXPORT HandoverRead {
  Refusal refused;                                   ///< Why the read could not happen.
  std::optional<store::Bytes> held;                  ///< What the cluster holds.
  std::optional<store::Bytes> brought;               ///< What the returning node brought.
  BroughtStanding standing = BroughtStanding::none;  ///< For a brought write: what the cluster knows of it.
  /// When neither side holds it: `named_and_gone`, or `copies_unreachable` while a node the bringer
  /// placed the domain's objects on has neither returned nor been marked gone.
  Absence absence = Absence::none;
  std::vector<NodeId> unheard;  ///< For `copies_unreachable`, those nodes.
};

/// Late data and hand-over, as a host sees them.
class DAGDA_EXPORT LateDataPort {
 public:
  /// Destroying it answers nothing; the batches stay kept.
  virtual ~LateDataPort() = default;
  /// The batches waiting on this node. Waits on nothing. Thread-safe.
  virtual std::vector<LateData> pending() const = 0;
  /// Called on `executor` for each batch as it is handed over; returns a token for unwatch.
  virtual uint64_t watch(boost::asio::any_io_executor executor, std::function<void(LateData)> notice) = 0;
  /// Withdraws a watch; waits for a notice in flight. Thread-safe.
  virtual void unwatch(uint64_t token) = 0;
  /// Reads a late write's value at `key` of the batch's space, beside what the cluster holds there.
  virtual void read_handover(uint64_t token, std::string key, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                             std::function<void(HandoverRead)> done) = 0;
  /// Reads an object under a hand-over: held, brought, or named and gone.
  virtual void read_handover(uint64_t token, const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                             std::function<void(HandoverRead)> done) = 0;
  /// Answers a batch. `decide_entry` is refused `domain_ended` where the catalogue still holds the end,
  /// `no_majority` while cut off, and `directory_recovering` while a catalogue set re-formed with a loss
  /// is being told its entries; the others wait on this node only. Thread-safe.
  virtual void answer(uint64_t token, LateAnswer answer, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                      std::function<void(DomainAnswer)> done) = 0;
};

/// Objects of a domain under version 10: classed writes, the spread reached, the four read answers.
class DAGDA_EXPORT ClassedObjects {
 public:
  /// Destroying it cancels nothing in flight.
  virtual ~ClassedObjects() = default;
  /// Writes an object of a class. Never refused for a shortfall of copies. Thread-safe.
  virtual void write(const domain::DomainId& domain, store::Bytes data, ClassedWrite how, boost::asio::any_io_executor executor,
                     std::function<void(SpreadEvidence)> done) = 0;
  /// Reads an object: one of the four answers of ObjectRead. Waits on the members that may hold it, to the deadline. Thread-safe.
  virtual void read(const domain::DomainId& domain, const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline,
                    boost::asio::any_io_executor executor, std::function<void(ObjectRead)> done) = 0;
};

// Heads spaces of a domain (design 4.1; round twelve). A space's identity is the cluster's, its
// domain's and its name: nothing is made at a first write, so nothing has to be agreed.

/// What opening a space of a domain came to.
struct DAGDA_EXPORT DomainSpaceOpened {
  /// `no_entry` on a node that does not hold the domain's entry; `domain_ended`; for a decided space,
  /// `domain_not_decided` in a domain to be and `no_majority` where its birth cannot be decided now.
  Refusal refused;
  SpaceOpened opened;  ///< What the open came to, as Context::Heads::open answers it.
};

/// The heads spaces of a storing system's domains.
class DAGDA_EXPORT DomainSpaces {
 public:
  /// Destroying it closes nothing; a space is closed as before.
  virtual ~DomainSpaces() = default;
  /// Opens the space `spec` describes in `domain` on this node, in a domain to be or decided, cut off or
  /// not. A merged space has no maker and no birth: any node holding the domain's entry opens it and may
  /// write first with no round trip, and two first writes made apart are one space, merged as concurrent.
  /// A decided space is born by an entry in the domain's directory, decided once. Waits on this node's
  /// replay, and for a decided space not yet born on a deciding half. Thread-safe.
  virtual void open(const domain::DomainId& domain, heads::SpaceSpec spec, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                    std::function<void(DomainSpaceOpened)> done) = 0;
};

}  // namespace dagda::v10
