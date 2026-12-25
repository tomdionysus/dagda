//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <boost/asio/any_io_executor.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dagda/domain/domain_id.h"
#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dannan/agree/agreement.h"
#include "dannan/agree/memory_store.h"
#include "dannan/crypto/suite.h"
#include "dannan/status/log.h"
#include "dannan/storage/file_system.h"

/// Dagda's durable half of Dannan's agreement: what an acceptor keeps, on disk
/// (TODO/2026-12-01-acceptor-store.md).
namespace dagda::agree {

/// How a DurableStore opens, and its bounds.
struct DurableStoreOptions {
  /// The host knows this node id has never voted in this space. Only then may a store that finds no
  /// files vote at once. Never true for a node whose disk was lost or replaced, though its directory
  /// is empty: its votes still count elsewhere. False is always safe: the store waits for caught_up().
  bool fresh = false;
  /// A value longer than this is refused, with everything kept beside it.
  size_t max_value_bytes = 16 * 1024 * 1024;
  /// Values up to this long stay in memory as well, and are read without touching the disk.
  size_t small_value_bytes = 4 * 1024;
  /// The most value bytes one sealed frame carries; a longer value is several frames.
  size_t chunk_bytes = 4 * 1024 * 1024;
  /// A segment file this long is followed by a new one.
  uint64_t segment_bytes = 64 * 1024 * 1024;
  /// A value is written whole again past this many deltas, or this many bytes of them.
  size_t fold_links = 64;
  /// See fold_links.
  size_t fold_bytes = 1024 * 1024;
  /// Keeps waiting for the disk hold at most this many bytes of values and deltas; a keep past it is
  /// refused, not kept and the store unharmed, and the agreement asks again. One keep alone is never
  /// refused for it. 0 means twice max_value_bytes.
  uint64_t max_queued_bytes = 0;
};

/// One agreement space's acceptor state, kept on disk, so a node that restarts still holds every
/// promise and value it answered for.
///
/// What keep() calls kept was synced first. Keeps that arrive while a sync is in flight share the
/// next one. Everything is sealed under the key given, bound to the domain, the space and the file
/// it was written to. The ballots and the small values are in memory; larger values are read from
/// disk when asked for.
///
/// The store votes (ready()) when its files say it is whole. It does not, until caught_up(), when
/// they are missing or damaged, when it had not caught up before the last restart, or when it
/// finds no files and the host has not said the space is fresh. A full disk refuses a keep and
/// nothing else; after any other failed write or sync, or a value that cannot be read back, it
/// stops voting and keeps nothing more until it is opened again.
///
/// After a crash, a write cut short at the end of the log was never answered for, so it is dropped
/// and the store votes. A note beside the log, written without a sync whenever the store falls idle,
/// says how far the log had been synced, and a log that ends before that has lost state. What stays
/// exposed is the last synced batch, damaged before its note reached the disk, and a disk that says
/// it synced what it did not: the store then votes, and the space may lose a committed write.
///
/// Thread-safe. Disk work runs in order on the disk executor, where the codec is called too; every
/// completion is posted to the completion executor. Destroying the store lets disk work already
/// queued finish there, so the file system must outlive the disk executor's work.
class DAGDA_EXPORT DurableStore final : public dannan::agree::AcceptorStore {
 public:
  /// The owner's summary of a value and how a delta is applied: MemoryStore's, with its defaults.
  using Codec = dannan::agree::MemoryStore::Codec;
  /// One of the agreement's slots.
  using Slot = dannan::agree::Slot;
  /// One register's name within a slot.
  using Name = dannan::agree::Name;

  /// What the store is made with; the references and executors outlive it.
  struct Parts {
    /// Where the files are kept.
    dannan::storage::FileSystem& files;
    /// The store's own directory, made if absent; no other store may use it.
    dannan::storage::Path directory;
    /// The node-local key.
    std::shared_ptr<const domain::StorageKey> key;
    /// The domain the space belongs to.
    domain::DomainId domain;
    /// The agreement space's name.
    std::string space;
    /// Where the disk work runs; it may block.
    boost::asio::any_io_executor disk;
    /// Where every completion is posted.
    boost::asio::any_io_executor completions;
    /// Where the store logs.
    dannan::status::ScopedLogger logger;
    /// The node's algorithms: the store seals with its AEAD, derives each file's key with its KDF
    /// and draws salts and nonces from its entropy, and makes no other cryptographic call.
    const dannan::crypto::Suite& suite;
  };

  /// Opens the store, reading its files whole: waits on the disk.
  /// @throws dannan::storage::StorageError if another holds the directory, or the disk fails a read
  ///   or a write; nothing is cut on a read that failed.
  /// @throws std::runtime_error for a file a newer version wrote, naming it; nothing is changed.
  explicit DurableStore(Parts parts, Codec codec = {}, DurableStoreOptions options = {});
  ~DurableStore() override;
  DurableStore(const DurableStore&) = delete;
  DurableStore& operator=(const DurableStore&) = delete;

  /// A value that cannot be read back is answered as held but not carried, never as absent.
  void load(Slot slot, std::span<const Name> names, bool every, bool values, std::function<void(dannan::agree::Held)> done) override;
  /// The space's floor only rises: the higher of the one held and the one given.
  void keep(Slot slot, const dannan::agree::Held& held, std::function<void(Kept)> done) override;
  /// Whether the store may vote: it has caught up, now or before a restart, is not bound to an act of
  /// founding that has not opened it, and has not failed.
  bool ready() const override;
  /// Every slot held, each with its state, for recovery and for a caller that lists them.
  void records(std::function<void(std::vector<std::pair<Slot, dannan::agree::SlotState>>)> done) override;
  /// The store may vote from now on, and after a restart.
  void caught_up() override;

  /// What to give page().
  struct PageBounds {
    /// The most names.
    size_t names = 1024;
    /// The most value bytes; a value longer than this comes alone.
    uint64_t value_bytes = 4 * 1024 * 1024;
    /// Without, each state's value is left empty and the disk is not read.
    bool values = true;
  };
  /// Some of a slot's names that hold a value, in the order of their bytes.
  struct Page {
    /// Each name with its state.
    std::vector<std::pair<Name, dannan::agree::AcceptorState>> names;
    /// Whether the slot holds more after the last of them.
    bool more = false;
  };
  /// The names of `slot` strictly after `after` (held or not), or from the first; nothing if a value
  /// could not be read. Page on by passing the last name given.
  void page(Slot slot, std::optional<Name> after, PageBounds bounds, std::function<void(std::optional<Page>)> done) const;

  /// What the store holds, for Status and tests.
  struct Figures {
    /// Names with any state, every slot together.
    size_t names = 0;
    /// Segment files, and their bytes.
    size_t segments = 0;
    /// See segments.
    uint64_t file_bytes = 0;
    /// Of those, the bytes still needed, about.
    uint64_t live_bytes = 0;
    /// Keeps made durable since it was opened, and the syncs they took.
    uint64_t keeps = 0;
    /// See keeps.
    uint64_t syncs = 0;
    /// Frames sealed since it was opened. Each is under its own file's key, drawn from the
    /// node-local key and that file's salt, so none counts against the node-local key itself.
    uint64_t seals = 0;
    /// It stopped on a fault; only opening it again clears that.
    bool failed = false;
  };
  /// Waits on nothing but the store's lock.
  Figures figures() const;

  /// Sixteen random bytes: the name of one act of founding, or of one opening of a store.
  using Token = std::array<uint8_t, 16>;
  /// What the store can prove to an act that founds its space, and what it did for the last call.
  struct Founding {
    /// Drawn afresh each time the store is opened: evidence with another opening is of another store,
    /// though its directory is the same.
    Token opening{};
    /// It has kept something, or cannot show that it never has. A vote is kept before it is given, so
    /// a store that has kept nothing has never voted.
    bool kept = false;
    /// It stopped on a fault, as Figures::failed says.
    bool failed = false;
    /// The acts it is bound to, the newest last; at most eight.
    std::vector<Token> bound;
    /// The act it was opened for.
    std::optional<Token> opened;
    /// The call did what it asks, now or before. False from founding().
    bool done = false;
  };
  /// What the store can prove now. Changes nothing.
  void founding(std::function<void(Founding)> done) const;
  /// Binds the store to `act`: from here, and after a restart, it does not vote until open_for() or
  /// caught_up(). Durable before it is answered. Refused, with nothing changed, if the store has kept
  /// anything, was opened for an act, has failed, has no room, or if `opening` is not this opening's.
  void bind(const Token& act, const Token& opening, std::function<void(Founding)> done);
  /// Lets a store bound to `act` vote, now and after a restart. Refused if it is not bound to it, or
  /// has kept anything since. Asked again for the act it was opened for, it is done already.
  void open_for(const Token& act, std::function<void(Founding)> done);

 private:
  class Core;
  const std::shared_ptr<Core> _core;
};

}  // namespace dagda::agree
