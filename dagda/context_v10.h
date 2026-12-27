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
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dagda/context.h"

// Version 10 of the contract, declared before it is served: what the cluster design
// (draft 4f, 2026-12-26) asks of the store for its stable parts. Fifth revision: a put
// says which space it is for, or that it is kept for the grace only. A hosted system
// writes its fakes against these declarations now; each noun is turned on by a step
// of the build and reported as it lands, and context_version moves to 10 when the
// last of them is served. Until then nothing here is implemented, and a name may
// still change by agreement with the hosts.
//
// The rules of context.h hold: every operation takes a deadline and the caller's
// executor and posts its completion there, never inline; a read that finds nothing
// succeeds with an empty value; nothing that happened on more than one node is a
// bare boolean. The blocking forms are waits on these and follow with each noun.
// A deadline counts from the call, whatever queue the call waits in, and one that is not
// positive throws std::invalid_argument. In version 10 the forms of context.h that take
// none are gone, so it does not serve a host built against an earlier version.
//
// A running reader or writer holds what it uses with Context::Heads::hold, on any space
// opened here (DomainSpaces::open) as on one opened through the context.
//
// Every put is for a space. It is made under the writer's hold, which is one space's, and that
// is how it names it: the put adds the object to the hold before it writes, and leaves on each
// holder a claim of that space, which stands until the commit given the hold has reached that
// holder or the hold is dropped without one. The writer hands the hold to the commit that names
// what was put. A put with no hold is refused `no_space_named`; bytes no space is to name are
// put with `grace_only`, which the evidence repeats. The writes and CONTROL puts of context.h
// take the same two in version 10 and are refused alike.
//
// A refusal is by name. The names are the design's (section 5) and their one list is
// Dannan's: `dannan::cluster::Reason`, `Refusal`, `Absence` and `Marks`, in
// dannan/cluster/reason.h. `Refusal` and `Absence` below are shaped as Dannan's and
// are replaced by them, by `using`, when this library is built on a Dannan that
// carries that header; `Refusal::reason` holds what `reason_name()` gives. `DecidedAt`,
// `DecidedBallot`, `LossMark` and the items of a decided hand-over are shaped as Dannan's
// `At`, `Ballot`, `LossMark`, `Stood`, `Brought` and `HandOverItem` and go the same way.
//
// "Gone, read again": a read at an older head, past the time its replaced objects are kept, answers
// `read_again` in the results of context.h (RegisterRead and the others that carry it). It is no
// fault and never "not found": the host reads again at the current head. A result here that
// carries such a result carries its `read_again` too.
namespace dagda::heads {
class OperationHold;
}  // namespace dagda::heads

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
  /// Named, and collected: a reference the store holds (a register naming the object, a claim) names it
  /// and no member holds it. A path only the host knows is not a reference.
  named_and_gone
};

// Places in the agreed order, and a set's loss (Dannan's contract 2).

/// A founding's identity, as Dannan gives it: empty for none.
using FoundingId = std::string;

/// Where a decided value stands. Ordered within one line of foundings only: values brought by members of
/// different foundings are not ordered by it, and the host judges between them.
struct DAGDA_EXPORT DecidedAt {
  uint64_t generation = 0;  ///< The founding's generation: one more than that of the founding it was made over.
  uint64_t formation = 0;   ///< The set's formation in it.
  uint64_t count = 0;       ///< The value's place in the register; nought, the register never held anything.
};

/// The ballot a value was accepted under.
struct DAGDA_EXPORT DecidedBallot {
  uint64_t number = 0;  ///< Its number.
  NodeId proposer{};    ///< Who proposed it.
};

/// A loss that opening a set reported: which formation opened with it, and what is known of it.
struct DAGDA_EXPORT LossMark {
  uint64_t generation = 0;         ///< The founding's generation; nought with `formation` nought, no loss.
  uint64_t formation = 0;          ///< The newest formation opened with a loss.
  std::string cause;               ///< What was lost, in words for an operator.
  std::vector<NodeId> seats_lost;  ///< The members whose stores were lost.
  /// Opened at a founding again for which no named node held a store of it: what was lost is not known
  /// and may be everything. A name found absent "may have been lost"; without this it was never made.
  bool made_with_no_store = false;
  /// Whether anything was lost.
  bool any() const noexcept { return generation != 0 || formation != 0; }
};

// Object classes (design 4.1; ruled in round twenty-nine). One domain has a small
// fixed set of classes named at its birth. A write and a reference name the class.

/// One class of a domain's objects.
struct DAGDA_EXPORT ObjectClass {
  std::string name;        ///< Unique in its domain, fixed at the domain's birth.
  uint32_t copies = 3;     ///< Copies kept of each object: what repair restores. At least one.
  uint32_t spread = 2;     ///< Copies a write seeks before it answers, from one to `copies`; a shortfall is reported, never refused.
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
  spread     ///< When the spread sought holds, or at the deadline with what was reached.
};

/// How a write of version 10 is made, beside WriteOptions.
struct DAGDA_EXPORT ClassedWrite {
  std::string object_class;               ///< The class written; empty, the domain's first class.
  WriteLevel level = WriteLevel::spread;  ///< When the write answers.
  /// At `spread`, the copies this write seeks; nought, the class's spread. Never above the class's
  /// copies: a greater count seeks them all. A majority of the copies is copies / 2 + 1.
  uint32_t spread = 0;
  /// The writer's hold, from Context::Heads::hold on the space whose commit is to name the object: the
  /// object is added to it before anything is written, and every holder keeps its copy for that space
  /// until the commit given this hold reaches it, or the last share of the hold goes with no commit. One hold
  /// serves every put of one commit. None, and not `grace_only`: refused `no_space_named`.
  std::shared_ptr<heads::OperationHold> hold;
  /// No space is to name the object: it is kept for the grace from its last put and may then go. Said on
  /// purpose, never a default. With `hold` too, the write throws std::invalid_argument.
  bool grace_only = false;
  WriteOptions options;  ///< Deadline, which must be positive, frame, cancellation and scope.
};

/// What a write reached, beside WriteEvidence.
struct DAGDA_EXPORT SpreadEvidence {
  /// Set only when the write could not happen at all, never for a shortfall: `no_space_named` for one
  /// with neither a hold nor `grace_only`.
  Refusal refused;
  WriteEvidence write;       ///< Each node's part, as before.
  std::string object_class;  ///< The class it was written under.
  /// Written with ClassedWrite::grace_only: nothing keeps these copies past the grace.
  bool grace_only = false;
  /// The members that may hold the class when the write was made, in reach or not: the agreed list's,
  /// by the class's capability. One on a node that is its cluster's only member.
  uint32_t members = 0;
  /// The copies sought: the write's count or the class's spread, and never above `members`. A cluster
  /// of one member seeks one and is not short; a member that is down still counts, and its copy is short.
  uint32_t spread_sought = 0;
  uint32_t spread_reached = 0;   ///< Copies durably held when the write answered.
  bool here = false;             ///< This node holds one of them.
  bool short_of_spread = false;  ///< Fewer than sought: a report. The rest is owed to repair.
  std::vector<NodeId> holders;   ///< The nodes that hold a copy.
};

// The object read's four answers (design 5).

/// A read's evidence. The four answers: found; not found and `Absence::none`, which is final (every
/// member answered or was retired, and none holds it or a reference to it); `copies_unreachable`;
/// `named_and_gone`. Under a hand-over neither not found nor `named_and_gone` is final.
struct DAGDA_EXPORT ObjectRead {
  Refusal refused;                  ///< Why the read could not happen at all.
  bool found = false;               ///< The bytes are in `result`.
  Absence absence = Absence::none;  ///< When not found: what more is known.
  ReadResult result;                ///< The bytes and their source, when found.
  std::vector<NodeId> unheard;      ///< For `copies_unreachable`, the members not heard.
  bool handover = false;            ///< Answered under a hand-over: `brought` may yet change it.
};

/// What making an object local came to: the same four answers, with no bytes handed back.
struct DAGDA_EXPORT ObjectLocal {
  Refusal refused;                  ///< Why it could not happen at all.
  bool here = false;                ///< This node holds the object on return.
  Absence absence = Absence::none;  ///< When not here: what more is known, as ObjectRead says.
  store::DataLocal local;           ///< How it was made local and the peers given up on, as before.
  std::vector<NodeId> unheard;      ///< For `copies_unreachable`, the members not heard.
  bool handover = false;            ///< Answered under a hand-over: `brought` may yet change it.
};

// The catalogue of domains (design 4.1): one a storing system, many domains a node.

/// What a domain is made with; fixed at its birth save the classes' settings.
struct DAGDA_EXPORT DomainSettings {
  std::string name;  ///< The name its writes are scoped under by default.
  /// Its object classes, the first being the one an empty class name means. None: the domain holds
  /// no object, and an object write to it is refused `no_such_class`.
  std::vector<ObjectClass> classes;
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
  /// A fixed domain: declared by the system with its release, never made by Catalogue::make. Its
  /// identity is drawn once for the cluster and reaches a node with the member list.
  bool fixed = false;
  /// The loss the set holding this entry opened with, if any. With `no_entry` and a loss, the entry may
  /// have been lost: not evidence that the domain was never made.
  LossMark loss;
};

/// What making, looking up or ending a domain answered.
struct DAGDA_EXPORT DomainAnswer {
  Refusal refused;    ///< `no_majority` for an end while cut off; `domain_ended` for deciding an ended one.
  DomainEntry entry;  ///< The entry as it stands after the call.
  /// The deadline passed with the change sent: it may yet be decided, and is not refused. The same call
  /// is safe to repeat, an end and a decided entry each being decided once.
  bool not_known_decided = false;
};

/// The catalogue of one storing system's domains.
class DAGDA_EXPORT Catalogue {
 public:
  using Done = std::function<void(DomainAnswer)>;  ///< A call's completion.
  /// Destroying it withdraws nothing; a watch is withdrawn by unwatch.
  virtual ~Catalogue() = default;
  /// Makes a domain a host makes; a fixed domain is declared with the system and never made here. Answers at once with its identity, `to_be`, on a node cut off
  /// or not: no round trip. The decided entry follows unchanged when a deciding half of the catalogue's set is in reach. Waits on this node's durable write
  /// only. Thread-safe.
  virtual void make(DomainSettings settings, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done) = 0;
  /// Looks a domain up in this node's copy of the catalogue. Waits on nothing. Thread-safe.
  virtual DomainEntry look(const domain::DomainId& id) const = 0;
  /// Looks up a fixed domain by the name its system declared it under. `no_entry` until its decided
  /// identity has reached this node: until then the node takes no write in it and refuses `no_entry`,
  /// naming it, cut off or not, so that two nodes apart never make one fixed domain as two. Waits on
  /// nothing. Thread-safe.
  virtual DomainEntry look_fixed(const std::string& name) const = 0;
  /// The domains this node knows, decided or to be. Waits on nothing. Thread-safe.
  virtual std::vector<DomainEntry> list() const = 0;
  /// Ends a domain: decided, so refused `no_majority` while cut off. Its bytes are freed when every
  /// member has read the end or was retired. Waits on a deciding half. Thread-safe.
  virtual void end(const domain::DomainId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done) = 0;
  /// Called on `executor` when a domain's entry changes state on this node; returns a token for unwatch.
  /// A fixed domain's decided identity reaching this node is such a change, from `no_entry` to `decided`:
  /// a host that found it refused waits for this and asks nothing in between.
  virtual uint64_t watch(boost::asio::any_io_executor executor, std::function<void(DomainEntry)> notice) = 0;
  /// Withdraws a watch: no notice begins after it returns. Waits for one still running, to `deadline`.
  /// True when none is running; false when one still ran at the deadline, so what it uses must stay.
  /// Called from inside the watch's own notice it does not wait for that one. Thread-safe.
  virtual bool unwatch(uint64_t token, std::chrono::milliseconds deadline) = 0;
};

// Late data, hand-over and a brought domain (design 3.9, 4.1, 4.9). Nothing is merged
// blind and nothing is dropped unasked: the host is handed it and answers.

/// Why data was handed to the host and not merged.
enum class LateWhy : uint8_t {
  below_frontier,  ///< A write the cluster may have deleted past: the space's dropped frontier covers it.
  after_end,       ///< Held here and not seen by the cluster when its space or domain ended.
  brought,         ///< Brought by a former or returning member whose old spaces were set aside.
  no_entry,        ///< Of a domain the catalogue does not know (see `LateData::may_have_ended`).
  options_differ,  ///< Written under settings that lost to another side's.
  /// Stamped beyond the cluster's bound by a clock that ran ahead: the write does not win by its stamp and
  /// is kept out of the space. What is to be kept is written anew; LateDataPort::keep_as_written does not merge it.
  clock_out_of_bounds
};

/// One batch of late data, kept on this node until the host answers or an operator ends it.
struct DAGDA_EXPORT LateData {
  uint64_t token = 0;  ///< Names the batch in `LateDataPort::answer`.
  /// Goes up each time the batch changes, as when another former member brings a value for one of its
  /// decided keys: an answer names the revision it was given to.
  uint64_t revision = 1;
  LateWhy why = LateWhy::brought;       ///< Why it was not merged.
  std::vector<NodeId> from;             ///< The members that brought it.
  bool decided = false;                 ///< Its space is a decided one: its keys are read with HandoverRead::decided.
  domain::DomainId domain{};            ///< The domain it belongs to.
  std::optional<heads::SpaceId> space;  ///< The space, when it is one space's.
  std::vector<ObjectId> named;          ///< Objects its writes name, kept with it.
  bool entry_known_decided = false;     ///< For `no_entry`: this node had seen the entry decided. Evidence, not a verdict.
  bool catalogue_set_lost = false;      ///< For `no_entry`: the catalogue's set was re-formed with a loss.
  bool may_have_ended = false;          ///< For `no_entry`: the domain may have been ended and its end since gone.
};

/// The host's answer to a batch.
enum class LateAnswer : uint8_t {
  /// The host has read it, kept what it wants (LateDataPort::keep_as_written) or written it anew; the
  /// batch goes. The batch is answered whole, after the host's own writes.
  take,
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

/// One side of a hand-over.
enum class HandoverSide : uint8_t {
  neither = 0,  ///< Neither side holds a write there.
  held,         ///< What the cluster holds.
  brought       ///< What the returning node brought.
};

/// One register key of a batch, as LateDataPort::keys lists it.
struct DAGDA_EXPORT LateKey {
  std::string key;                                   ///< The key in the batch's space.
  BroughtStanding standing = BroughtStanding::none;  ///< What this node knows of the brought write.
  bool removal = false;                              ///< The brought write is a removal, not a value.
};

/// A page of a batch's keys.
struct DAGDA_EXPORT LateKeys {
  Refusal refused;            ///< Why the list could not be read.
  std::vector<LateKey> keys;  ///< In key order.
  std::string next;           ///< Pass as `after` for the next page; empty at the end.
};

/// What keeping a brought key as written came to.
struct DAGDA_EXPORT KeptAsWritten {
  Refusal refused;                                   ///< Why nothing was merged.
  BroughtStanding standing = BroughtStanding::none;  ///< What the cluster knew of the brought write.
  bool merged = false;                               ///< The brought write is merged here at its own stamp and spreads as any write does.
  /// Nothing was merged and nothing can be this way: the key is a decided one, or its stamp is beyond the
  /// bound. The host writes what it wants of it as an ordinary change.
  bool write_anew = false;
  /// Which side the key now reads as, by the space's rule: `held` where a later write or a removal
  /// the cluster saw stands, `brought` where the brought write does.
  HandoverSide stands = HandoverSide::neither;
};

/// What a decided key held in this founding, at one moment.
struct DAGDA_EXPORT DecidedStood {
  std::optional<store::Bytes> value;  ///< None: a removal, or nothing ever (`at.count` nought).
  DecidedAt at;                       ///< Where it stands.
  FoundingId founding;                ///< The founding it was decided under.
  bool known_decided = false;         ///< False: carried over a founding again and not known to be decided.
};

/// One value a former member brought for a decided key: decided, or accepted and never learnt decided.
struct DAGDA_EXPORT DecidedBrought {
  NodeId from{};                      ///< Who brought it.
  FoundingId member_of;               ///< The founding it was a member of.
  std::optional<store::Bytes> value;  ///< None: a removal, which is the host's to apply.
  /// Where it stands and the ballot it was accepted under, both as the key is READ in the store that was
  /// brought: where it was not written since its set last opened, the opening's, not the older ones.
  DecidedAt at;
  DecidedBallot ballot;        ///< As `at` says.
  FoundingId founding;         ///< The founding it was decided or accepted under.
  bool known_decided = false;  ///< Its bringer knew it decided. False says nothing either way.
};

/// A decided key of a hand-over. Nothing brought is applied: the host writes what it keeps by an
/// ordinary decided change and then answers the batch.
struct DAGDA_EXPORT DecidedHandover {
  DecidedStood as_founded;     ///< The value this founding began with, kept until every former member is back or declared gone.
  DecidedStood now;            ///< The value now.
  bool changed_since = false;  ///< Whether it was changed since the founding.
  /// What was brought, grouped by the founding its bringers were members of. Within one founding the
  /// first is the one that may have been decided last: the later generation and formation, then the
  /// higher ballot. Between foundings there is no order, and a later one is not put first.
  std::vector<DecidedBrought> brought;
};

/// What a hand-over read found: both sides, for the host to choose.
struct DAGDA_EXPORT HandoverRead {
  Refusal refused;                      ///< Why the read could not happen.
  std::optional<store::Bytes> held;     ///< What the cluster holds; none where it holds a removal or nothing.
  std::optional<store::Bytes> brought;  ///< What the returning node brought; none where it brought a removal or nothing.
  /// For a key: each side's register as it was written, with its value, the objects it names, its
  /// stamp, the node that wrote it and whether it is a removal. None where that side never held the key.
  std::optional<heads::Register> held_register;
  std::optional<heads::Register> brought_register;   ///< The same, for the brought side.
  HandoverSide first = HandoverSide::neither;        ///< For a key: the side the space's own rule puts first.
  BroughtStanding standing = BroughtStanding::none;  ///< For a brought write: what the cluster knows of it.
  /// When neither side holds it: `named_and_gone`, or `copies_unreachable` while a node the bringer
  /// placed the domain's objects on has neither returned nor been marked gone.
  Absence absence = Absence::none;
  std::vector<NodeId> unheard;  ///< For `copies_unreachable`, those nodes.
  /// For a key of a decided space, and set for no other: every value there is. `held` and `brought` are
  /// then not filled in, since more than one member may have brought one.
  std::optional<DecidedHandover> decided;
};

/// The head a batch of one space brought, for a host whose space is not a register map, or that
/// chooses over the whole of it.
struct DAGDA_EXPORT BroughtHead {
  Refusal refused;       ///< Why it could not be read.
  heads::Record record;  ///< The head's record as its writer made it.
  heads::State state;    ///< Its state's bytes, decoded by the space's codec.
  /// Reads the tree the state names, from the batch, and writes nothing. It holds what was brought and
  /// no more: a node neither brought nor held here is not found. Good until the batch is answered; a
  /// read after that throws as for a node not found.
  std::shared_ptr<const heads::TreeNodeStore> tree;
};

/// What merging a batch's brought head came to.
struct DAGDA_EXPORT BroughtMerged {
  Refusal refused;      ///< Why it could not happen at all.
  bool merged = false;  ///< The brought head is merged here, and spreads as any commit does.
  /// With `merged` false and nothing refused: the head reaches below the space's dropped frontier, and
  /// the host did not say to merge it all the same.
  bool below_frontier = false;
  heads::HeadIdentity at;  ///< The head this node stands at after the call.
  std::string why;         ///< Where the space's own merge could not be made with what is in reach: its words.
};

/// What answering a batch came to.
struct DAGDA_EXPORT LateAnswered {
  /// The batch has a later revision than the one answered: nothing was done. Read it again.
  bool changed_since = false;
  uint64_t revision = 0;  ///< The batch's revision now; nought where there is no such batch.
  DomainAnswer domain;    ///< For `decide_entry` and `end_domain`, the domain's own answer; its `refused` is any answer's refusal.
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
  /// Withdraws a watch: no notice begins after it returns. Waits for one still running, to `deadline`.
  /// True when none is running; false when one still ran at the deadline, so what it uses must stay.
  /// Called from inside the watch's own notice it does not wait for that one. Thread-safe.
  virtual bool unwatch(uint64_t token, std::chrono::milliseconds deadline) = 0;
  /// Lists the register keys of a batch of one space, `limit` at most from after `after` (empty: from
  /// the first), each with its standing as this node knows it. Waits on this node only. Thread-safe.
  virtual void keys(uint64_t token, std::string after, uint32_t limit, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                    std::function<void(LateKeys)> done) = 0;
  /// Keeps one brought key as it was written: merged under its own stamp, writer and number by the
  /// space's ordinary rule, so a write made since anywhere still wins and nothing is re-stamped. Where
  /// the cluster saw the write and removed it the removal stands and nothing is merged. A write below
  /// the dropped frontier is merged only with `below_frontier_too`, the host knowing it cannot be told
  /// from one removed and forgotten; otherwise nothing is merged and the answer's standing says so. A key
  /// of a decided space, and a batch that is `clock_out_of_bounds`, are not merged and answer `write_anew`.
  /// Waits on this node's durable write only. Thread-safe.
  virtual void keep_as_written(uint64_t token, std::string key, bool below_frontier_too, std::chrono::milliseconds deadline,
                               boost::asio::any_io_executor executor, std::function<void(KeptAsWritten)> done) = 0;
  /// Reads a late write's value at `key` of the batch's space, beside what the cluster holds there.
  virtual void read_handover(uint64_t token, std::string key, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                             std::function<void(HandoverRead)> done) = 0;
  /// Reads the head a batch of one space brought: its record, its state and its tree. Waits on this
  /// node only. Thread-safe.
  virtual void read_head(uint64_t token, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(BroughtHead)> done) = 0;
  /// Merges the whole head a batch brought with the cluster's, by the merge the space was opened with
  /// (heads::Merge, a register map's own for a register space). Its writes keep their stamps, writers
  /// and numbers: nothing is written anew. A head that reaches below the dropped frontier may bring back
  /// what was removed and forgotten, so it is merged only with `below_frontier_too`; otherwise nothing is
  /// merged and the answer says so. The batch stays until it is answered. Waits on this node's durable
  /// write only. Thread-safe.
  virtual void merge_head(uint64_t token, bool below_frontier_too, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                          std::function<void(BroughtMerged)> done) = 0;
  /// Reads an object under a hand-over: held, brought, or named and gone.
  virtual void read_handover(uint64_t token, const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                             std::function<void(HandoverRead)> done) = 0;
  /// Answers a batch as it stood at `revision`. `decide_entry` is refused `domain_ended` where the catalogue still holds the end,
  /// `no_majority` while cut off, and `directory_recovering` while a catalogue set re-formed with a loss
  /// is being told its entries; the others wait on this node only. Thread-safe.
  virtual void answer(uint64_t token, uint64_t revision, LateAnswer answer, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                      std::function<void(LateAnswered)> done) = 0;
};

/// Objects of a domain under version 10: classed writes, the spread reached, the four read answers.
class DAGDA_EXPORT ClassedObjects {
 public:
  /// Destroying it cancels nothing in flight.
  virtual ~ClassedObjects() = default;
  /// Writes an object of a class, by `how.options.deadline`, for the space `how.hold` is on or for the grace
  /// only. Never refused for a shortfall of copies. Puts under one hold are begun one at a time, as its
  /// single owner adds to it; otherwise thread-safe.
  virtual void write(const domain::DomainId& domain, store::Bytes data, ClassedWrite how, boost::asio::any_io_executor executor,
                     std::function<void(SpreadEvidence)> done) = 0;
  /// Reads an object: one of the four answers of ObjectRead. Waits on the members that may hold it, to
  /// `options.deadline`. Thread-safe.
  virtual void read(const domain::DomainId& domain, const ObjectId& id, ReadOptions options, boost::asio::any_io_executor executor,
                    std::function<void(ObjectRead)> done) = 0;
  /// Makes an object local: held and valid, else fetched and written here. A read alone leaves no copy.
  /// Waits as read does, and on this node's durable write, both by `options.deadline`. Thread-safe.
  virtual void ensure_local(const domain::DomainId& domain, const ObjectId& id, ReadOptions options, boost::asio::any_io_executor executor,
                            std::function<void(ObjectLocal)> done) = 0;
};

// Heads spaces of a domain (design 4.1; round twelve). A space's identity is the cluster's, its
// domain's and its name: nothing is made at a first write, so nothing has to be agreed.

/// What opening a space of a domain came to.
struct DAGDA_EXPORT DomainSpaceOpened {
  /// `no_entry` on a node that does not hold the domain's entry; `domain_ended`; for a decided space,
  /// `domain_not_decided` in a domain to be and `no_majority` where its birth cannot be decided now.
  /// On a node not yet founded a decided space is refused `not_founded`, and `opened.why` names the
  /// founding command to run.
  Refusal refused;
  SpaceOpened opened;  ///< What the open came to, as Context::Heads::open answers it.
  /// For a decided space's birth: the deadline passed with the birth sent; it may yet be decided, and is
  /// not refused. The same open is safe to repeat, a birth being decided once.
  bool not_known_decided = false;
  /// The loss the space opened with, if any: with `made_with_no_store` it was opened at a founding again
  /// with no store of it in hand, and a key found absent may have been lost.
  LossMark loss;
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
  ///
  /// When this node joins another founding as a former member its stores are bound to that founding and
  /// what they held is set aside as brought data. Every call through a space opened before then fails,
  /// saying `other_founding`, and the host opens the space again. A commit under way then either is in
  /// what was set aside or fails; it is never in the new founding's space.
  virtual void open(const domain::DomainId& domain, heads::SpaceSpec spec, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                    std::function<void(DomainSpaceOpened)> done) = 0;
};

// Where this node stands in a space (design 5). A member back in reach (Dannan's Nodes::watch) is not
// thereby caught up on any space: this says which it is, space by space.

/// Where this node stands in one space, as it knows now. All false until the space is open here.
struct DAGDA_EXPORT SpaceStanding {
  /// Latched: since this node last joined, came back with an older copy, lost a store or rejoined after a
  /// fork, a formation with it has opened here and it holds the state; for a merged space, it has merged from
  /// more than half of the space's holders. Lost only by one of those events. Nothing found and not arrived is
  /// "ask again", never "not found".
  bool arrived = false;
  bool not_behind = false;       ///< Behind no holder it reaches now, however few: true of a node that reaches none.
  uint32_t holders_reached = 0;  ///< The holders it reaches now, itself not counted.
  /// Not behind, and it and the holders it reaches are more than half of them: what
  /// Context::Heads::caught_up answers. Gained and lost as its contact changes.
  bool caught_up = false;
  /// For a decided space: it has arrived, is in touch with a deciding half and may decide now. Never set for a
  /// merged one, whose writes need none.
  bool may_decide = false;
};

/// A watch on a space's standing.
struct DAGDA_EXPORT StandingWatch {
  Refusal refused;     ///< Why there is no watch, as when the space is not open here.
  uint64_t token = 0;  ///< Passed to SpaceStandings::unwatch.
};

/// Where this node stands in each space it has open.
class DAGDA_EXPORT SpaceStandings {
 public:
  /// Destroying it withdraws nothing; a watch is withdrawn by unwatch.
  virtual ~SpaceStandings() = default;
  /// The standing as last known; none for a space not open here. No peer is asked. Waits on nothing. Thread-safe.
  virtual std::optional<SpaceStanding> look(const heads::SpaceId& space) const = 0;
  /// Called on `executor`, never inline, with the standing once and then each time any part of it changes, either
  /// way, in order. Thread-safe.
  virtual StandingWatch watch(const heads::SpaceId& space, boost::asio::any_io_executor executor, std::function<void(SpaceStanding)> notice) = 0;
  /// Withdraws a watch: no notice begins after it returns. Waits for one still running, to `deadline`.
  /// True when none is running; false when one still ran at the deadline, so what it uses must stay.
  /// Called from inside the watch's own notice it does not wait for that one. Thread-safe.
  virtual bool unwatch(uint64_t token, std::chrono::milliseconds deadline) = 0;
};

// Entry versions of a merged register space: what a claim made elsewhere (a name held by a
// decided set, say) keeps of the entry it was made for, to tell later whether a node that
// does not find it has seen it and moved on, or has not heard of it.

/// Names what a read of one key found. Opaque: it is stored and handed back, never read, compared or
/// ordered by a host. It names the key's whole entry, its siblings and a removal's marker included, so
/// any later write to the key makes another, whichever part of the value that write changed.
struct DAGDA_EXPORT EntryVersion {
  /// Its bytes, at most `max_bytes`, to be kept in a value. Empty: nothing was found, so nothing is named.
  store::Bytes bytes;
  static constexpr size_t max_bytes = 1024;  ///< The most `bytes` ever holds.
  /// Whether it names an entry.
  bool named() const noexcept { return !bytes.empty(); }
};

/// Whether this node's copy of a space holds what an EntryVersion names, or has moved past it.
enum class Covering : uint8_t {
  /// It cannot be told: the entry expired, a removal's marker was dropped, the copy was restored from an
  /// older one, or the version is of another space or form. So is a key that holds nothing at all, neither
  /// value nor marker: an absent thing is no evidence. Never grounds to give a claim up; that is
  /// an operator's act. The default, so that an answer not filled in proves nothing.
  cannot_say = 0,
  covers,         ///< This copy has seen that entry: what it reads at the key now is that or came after it.
  does_not_cover  ///< This copy has not seen it: it may yet arrive. Ask again; never "gone".
};

/// A version of a key that this node keeps out of the space, for the host to judge.
struct DAGDA_EXPORT MarkedVersion {
  heads::Register value;             ///< The register as it was written.
  bool late = false;                 ///< It arrived after the space had dropped what would have judged it.
  bool clock_out_of_bounds = false;  ///< Its stamp lies beyond the cluster's bound: it never wins by that stamp.
  uint64_t token = 0;                ///< The batch of late data that holds it (LateDataPort).
};

/// A key's entry with its version.
struct DAGDA_EXPORT VersionedRead {
  Refusal refused;                 ///< Why the read could not happen.
  RegisterRead read;               ///< As Context::Registers::get_register answers: a removal's marker with its flag.
  EntryVersion version;            ///< Names what was found; not named where nothing was.
  SpaceStanding standing;          ///< Where this node stood in the space when it read.
  bool version_too_large = false;  ///< The entry has more siblings than a version can name: settle them, then read again.
  /// The key's versions kept out of the space, each with its marks. They are in no head, so `read` is the
  /// same on every node at one head and none of its versions carries a mark; these are this node's only,
  /// until their batch is answered. A host's merge is handed what the heads hold and never these: what it
  /// wants of them it writes as an ordinary commit.
  std::vector<MarkedVersion> set_aside;
};

/// What asking after a version answered, both parts read at one head.
struct DAGDA_EXPORT CoveringRead {
  Refusal refused;                           ///< Why the question could not be asked; `covering` is then `cannot_say`.
  Covering covering = Covering::cannot_say;  ///< Whether this copy has seen the entry asked after.
  /// Whether the entry asked after is the key's whole entry in `now`, rather than one written over since. Only
  /// ever set with `covers`; a sibling written beside it is a write since. Unset is not "replaced" where
  /// `covering` is not `covers`. It speaks for this copy only: a later write may exist that has not arrived.
  bool stands_now = false;
  VersionedRead now;  ///< What the key reads as now, at the head `covering` was judged at.
};

/// Reads of a merged register space that name what they found.
class DAGDA_EXPORT EntryVersions {
 public:
  /// Destroying it cancels nothing in flight.
  virtual ~EntryVersions() = default;
  /// Reads `key` with its version, from the head this node holds: no peer is asked. Thread-safe.
  virtual void read(const heads::SpaceId& space, std::string key, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                    std::function<void(VersionedRead)> done) = 0;
  /// Whether this node's copy has seen the entry `version` names at `key`. In a space that keeps both of
  /// two concurrent writes it is judged by what the head has incorporated, never by which write is the
  /// later: a later write need not have seen an earlier. In one where the later write wins, by the
  /// space's own order. A version not named is `cannot_say`. No peer is asked. Thread-safe.
  virtual void covers(const heads::SpaceId& space, std::string key, EntryVersion version, std::chrono::milliseconds deadline,
                      boost::asio::any_io_executor executor, std::function<void(CoveringRead)> done) = 0;
};

}  // namespace dagda::v10
