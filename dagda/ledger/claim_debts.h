//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dagda/ledger/sealed_journal.h"
#include "dagda/store/object_id.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/status/log.h"

namespace dagda::ledger {

using contract::NodeId;

/// A claim on an object this node does not hold, which its own claims ledger therefore cannot tell of.
struct DAGDA_EXPORT ElsewhereClaim {
  /// DATA or CONTROL.
  contract::RetentionClass object_class = contract::RetentionClass::data;
  /// The object.
  store::ObjectId id{};
  /// The claim's dot.
  contract::RetentionDot dot{};
  /// Ordered by class, id and dot.
  auto operator<=>(const ElsewhereClaim&) const = default;
};

/// How far a walk of what a member is owed has got.
struct DAGDA_EXPORT WalkCursor {
  /// What is walked, in this order.
  enum class Stage : uint8_t {
    data = 1,       ///< This node's DATA claims.
    control = 2,    ///< This node's CONTROL claims.
    elsewhere = 3,  ///< The claims on objects not held here, walked whole.
  };
  /// The stage in hand.
  Stage stage = Stage::data;
  /// The last id of the stage walked; zero at its start.
  store::ObjectId after{};
  /// By stage, then id.
  auto operator<=>(const WalkCursor&) const = default;
};

/// ClaimDebts::owe() refused: the claims on objects not held here are at their bound.
class DAGDA_EXPORT ClaimDebtsFull final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/// The members that may lack claims this node has made: a commit's claims are made here before it is
/// answered and on the peers after, so each other member is marked behind, durably, before the answer. The
/// mark says nothing of which claims: those are in this node's claims ledger, and a member whose direct
/// claims did not all land has that ledger walked for it. What is kept grows with the members and not with
/// what is claimed while one is away, but for the claims on objects this node does not hold
/// (ElsewhereClaim), which are kept by object, up to a bound, until every member marked has them.
///
/// A sealed journal under the node-local key, one frame a change, compacted once its frames outnumber what
/// it holds by far. The attempts on the peers are in memory alone: after a restart a member that was marked
/// is walked, whatever had landed.
///
/// Thread-safe. The operations that change a mark wait on the state device; the reads wait on nothing.
class DAGDA_EXPORT ClaimDebts {
 public:
  /// The journal's associated data: what it is, and its version.
  static constexpr std::array<uint8_t, 8> aad{'c', 'l', 'm', 'd', 'e', 'b', 't', '1'};
  /// The claims on objects not held here that are kept, unless told otherwise.
  static constexpr size_t max_elsewhere = size_t{1} << 18;
  /// Names one commit's attempt on the peers. Zero is none.
  using Ticket = uint64_t;

  /// Opens the record at `path`, replaying it; creates nothing until the first mark. Throws
  /// std::invalid_argument without a key, and std::runtime_error for a file that cannot be read or holds a
  /// frame this reader refuses. `files` makes its compaction durable, and its owner keeps it alive.
  ClaimDebts(std::filesystem::path path, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger, dannan::storage::FileSystem& files,
             size_t elsewhere_max = max_elsewhere, JournalRead read = read_journal_file);
  /// Not copyable.
  ClaimDebts(const ClaimDebts&) = delete;
  /// Not copyable.
  ClaimDebts& operator=(const ClaimDebts&) = delete;

  /// Marks each of `members` behind the first time this record is begun, and never again: the claims a
  /// store made before it kept this record were owed in memory alone, and no one knows which were lost.
  /// Durable before it returns, with one sync, the marks and that it was begun together or, after a crash,
  /// begun again. True when this was the first time. Throws std::runtime_error when the write fails.
  bool begin(const std::vector<NodeId>& members) DANNAN_EXCLUDES(_mutex);

  /// Marks each of `members` behind, and keeps `elsewhere`, durably before it returns, with one sync; the
  /// attempt is outstanding on each until landed() or failed(). Called once the claims held here are in this
  /// node's ledger and before the commit is accepted, so that a walk begun after covers them. Writes nothing
  /// for a member already marked, or, while it is walked, already marked again. Zero, and nothing kept,
  /// with no member. Throws ClaimDebtsFull, having kept nothing, past the bound, and std::runtime_error when
  /// the write fails.
  Ticket owe(const std::vector<NodeId>& members, const std::vector<ElsewhereClaim>& elsewhere = {}) DANNAN_EXCLUDES(_mutex);
  /// Every claim of `ticket` that `member` was to hold is made there.
  void landed(const NodeId& member, Ticket ticket) DANNAN_EXCLUDES(_mutex);
  /// One was not, or the member is away: it is walked. Neither does anything for a ticket no longer
  /// outstanding, as one a walk has covered since.
  void failed(const NodeId& member, Ticket ticket) DANNAN_EXCLUDES(_mutex);
  /// The same for every member `ticket` is still outstanding on. In memory alone: waits on nothing.
  void failed(Ticket ticket) DANNAN_EXCLUDES(_mutex);

  /// What to do for `member`, which is present: the place to walk on from, or nothing. A member all of
  /// whose attempts landed has its mark cleared here; one with an attempt outstanding is left to it. Throws
  /// std::runtime_error when the write fails.
  std::optional<WalkCursor> next(const NodeId& member) DANNAN_EXCLUDES(_mutex);
  /// The walk of `member` has made every claim up to `cursor`. Ignored for a member that is not walked.
  void advanced(const NodeId& member, const WalkCursor& cursor) DANNAN_EXCLUDES(_mutex);
  /// The walk of `member` has come to its end: the mark goes, unless a commit was made meanwhile whose
  /// attempt has not landed, which next() then answers for.
  void finished(const NodeId& member) DANNAN_EXCLUDES(_mutex);
  /// `member` is a member no longer: its mark goes. False when it had none.
  bool retired(const NodeId& member) DANNAN_EXCLUDES(_mutex);

  /// Lets go of the claims on objects not held here that every member marked has: its direct attempt
  /// landed, or a walk begun after has ended. A node that is never without an attempt outstanding clears no
  /// mark, and would fill the record. `apart` are members that keep none of these back and stay marked: one that
  /// runs no store holds no copy, and one no roster knows may never return. How many went. The journal
  /// loses them at its next compaction; found again at an open, they are walked again.
  size_t drop_covered(const std::set<NodeId>& apart = {}) DANNAN_EXCLUDES(_mutex);

  /// The members marked, in id order.
  std::vector<NodeId> behind() const DANNAN_EXCLUDES(_mutex);
  /// Those a walk is owed to or is under way on, in id order: a mark alone may be only a commit whose
  /// attempt on the member is outstanding.
  std::vector<NodeId> lacking() const DANNAN_EXCLUDES(_mutex);
  /// The claims kept on objects not held here, in order.
  std::vector<ElsewhereClaim> elsewhere() const DANNAN_EXCLUDES(_mutex);
  /// How many of those are kept.
  size_t elsewhere_size() const DANNAN_EXCLUDES(_mutex);
  /// How many may be, past which owe() refuses.
  size_t elsewhere_bound() const noexcept { return _elsewhere_max; }
  /// Frames in the journal now, for tests of what is written.
  size_t frames() const DANNAN_EXCLUDES(_mutex);

 private:
  // What is durable of one member.
  struct Mark {
    bool walking = false;
    // A commit was marked since the walk began.
    bool again = false;
    WalkCursor cursor;
  };
  // The attempts on one member, since the start or since its walk began.
  struct Attempts {
    std::set<Ticket> outstanding;
    // The first that was missed; zero for what was owed before the start.
    std::optional<Ticket> missed;
    // The first the walk in hand is made for, until it ends.
    std::optional<Ticket> walked_for;

    void miss(Ticket ticket) { missed = std::min(missed.value_or(ticket), ticket); }
    // The first ticket whose claims the member may lack.
    std::optional<Ticket> first_lacking() const;
  };

  void write(const NodeId& member, const Mark& mark) DANNAN_REQUIRES(_mutex);
  void clear(const NodeId& member) DANNAN_REQUIRES(_mutex);
  void apply(std::span<const uint8_t> frame) DANNAN_REQUIRES(_mutex);
  void forget(const NodeId& member) DANNAN_REQUIRES(_mutex);
  void compact_if_due() DANNAN_REQUIRES(_mutex);
  void compact() DANNAN_REQUIRES(_mutex);
  size_t held() const DANNAN_REQUIRES(_mutex) { return _marks.size() + _elsewhere.size() + (_begun ? 1 : 0); }

  const std::filesystem::path _path;
  const std::shared_ptr<const domain::StorageKey> _key;
  const dannan::status::ScopedLogger _logger;
  dannan::storage::FileSystem& _files;
  const size_t _elsewhere_max;
  const JournalRead _read;
  mutable dannan::contract::Mutex _mutex;
  std::unique_ptr<SealedJournal> _journal DANNAN_GUARDED_BY(_mutex);
  std::map<NodeId, Mark> _marks DANNAN_GUARDED_BY(_mutex);
  std::map<NodeId, Attempts> _attempts DANNAN_GUARDED_BY(_mutex);
  // Each with the last commit that made it; zero for one found at the open.
  std::map<ElsewhereClaim, Ticket> _elsewhere DANNAN_GUARDED_BY(_mutex);
  bool _begun DANNAN_GUARDED_BY(_mutex) = false;
  Ticket _last_ticket DANNAN_GUARDED_BY(_mutex) = 0;
  size_t _frames DANNAN_GUARDED_BY(_mutex) = 0;
};

}  // namespace dagda::ledger
