//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dagda/ledger/object_trie.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/status/log.h"

namespace dagda::ledger {

/// The object classes a held object was written under, as far as this node knows. An object
/// written under several is of each of them.
struct DAGDA_EXPORT HeldClasses {
  /// It may be of classes not listed here: the record was lost and rebuilt from the disk, which
  /// does not say. Such an object is never removed as surplus.
  bool unknown = false;
  /// It was written with no class named, so it is of the class its stored kind has.
  bool stored_kind = false;
  /// The classes named by its writes.
  std::set<std::string> names;
  /// Equal when all three are.
  bool operator==(const HeldClasses&) const = default;
};

/// An object and what a holder of it says of its classes.
struct DAGDA_EXPORT ObjectClasses {
  /// The object.
  ObjectId id;
  /// What is said.
  HeldClasses classes;
};

/// What a put says of its object's classes.
struct DAGDA_EXPORT PutClasses {
  /// Who says it.
  enum class Said : uint8_t {
    nothing,  ///< Nobody: the object is of its stored kind's class, or of unknown class once any was named.
    writer,   ///< The writer, who wrote it under these.
    holder,   ///< Another holder, whose copy it is and whose record says these.
  };
  /// Who says it.
  Said said = Said::nothing;
  /// What is said; read only when something is.
  HeldClasses classes;
  /// A write under `object_class`; empty for one that names none.
  static PutClasses written(const std::string& object_class) {
    PutClasses out{.said = Said::writer, .classes = {}};
    if (object_class.empty())
      out.classes.stored_kind = true;
    else
      out.classes.names.insert(object_class);
    return out;
  }
  /// A copy from a holder whose record says `classes`.
  static PutClasses copied(HeldClasses classes) { return {.said = Said::holder, .classes = std::move(classes)}; }
};

// Which objects one local store holds (requirement L3), kept on the state
// device so a restarted store knows at once instead of walking its disk.
// Once seeded it is the store's whole answer to "do I hold this"; until then
// the store answers as it always has and only queues what changes. A held
// record's value is 1 as eight big-endian bytes for an object of its stored
// kind's class, and says the classes for any other (HeldClasses). Its files are
// Macha's layout v18's: the trie's, `seeded` and `verify-next`; the trie is
// sealed under the node-local key. `classed` joins them, durably, before the
// first record that names a class: from then an object found on the disk with no
// record is of unknown class, where before it no object had one.
//
// The store queues each change under its own index lock, so they are queued
// in the order they happened, and flushes outside that lock: a flush
// journals the queue (an fsync) without holding the lookup lock, then
// installs it, so a lookup never waits on another write's sync. Until
// seeded a flush leaves the queue alone, so the seed's build never holds a
// write up. Thread-safe.
class DAGDA_EXPORT HeldLedger {
 public:
  // Opens the trie in `dir`. Throws as ObjectTrie's constructor does. `files`
  // makes its writes durable; its owner keeps it alive.
  HeldLedger(std::filesystem::path dir, std::shared_ptr<const domain::StorageKey> key, ObjectTrie::Options options, dannan::status::ScopedLogger logger,
             dannan::storage::FileSystem& files);

  // Whether it holds a complete record: seeded once, kept since. Waits on
  // nothing.
  bool seeded() const noexcept { return _seeded.load(std::memory_order_acquire); }
  // From the record once seeded; nothing before. May wait on the state
  // device, and on an install.
  std::optional<bool> held(const ObjectId&) const;
  // The recorded ids whose first two bytes are `prefix` (big-endian), in
  // order. Waits as held() does.
  std::vector<ObjectId> held_with_prefix(uint16_t prefix) const;
  // Queues a change. The caller holds the lock that orders its changes.
  // Waits on nothing. An object recorded held keeps the classes it has; one
  // with no record is of its stored kind's class, or of unknown class once
  // this ledger has named any.
  void record(const ObjectId&, bool held);
  /// The longest class name a record keeps, in bytes.
  static constexpr size_t max_class_name = 255;
  /// The most classes a record names; one of more is recorded with `unknown`.
  static constexpr size_t max_classes = 32;
  /// Queues that the object is held and was written under `object_class`, beside the classes it
  /// has; empty for a write that named none: record_put() of a write, of an object that may be held.
  void record_written(const ObjectId& id, const std::string& object_class);
  /// Queues that the object is held and what its put says of its classes. A writer's are added to
  /// those it has. A holder's are all it has when it had no record, and
  /// are learnt (learn()) when it had one. `anew`: the put installed it, so it was not held before
  /// and a seed's record of it says nothing of its classes. One not anew that says nothing new
  /// writes nothing. As record() otherwise. Throws as check() does, queueing nothing.
  void record_put(const ObjectId& id, const PutClasses& classes, bool anew);
  /// Throws std::invalid_argument when a name in `classes` is longer than max_class_name.
  static void check(const PutClasses& classes);
  /// The classes a held record's value says. One this version cannot read, or one that names none
  /// at all, is of an object of unknown class.
  static HeldClasses classes_of(const Bytes& value);
  /// The value that records them: the same bytes at every holder of the same classes. They are
  /// within max_classes and max_class_name.
  static Bytes value_of(const HeldClasses& classes);
  /// What two holders' records of one object say together, the same whichever is given first: every
  /// class either names, the first max_classes of them in order, and unknown when neither knows, or
  /// when one was left out, now or before (an unknown record with max_classes names). Joined again
  /// with either it is unchanged, so holders that learn from each other come to agree.
  static HeldClasses join(const HeldClasses& a, const HeldClasses& b);
  /// join() of two records' values, as a value: a TrieUnion's Join for held tries.
  static Bytes join_values(const Bytes& a, const Bytes& b);
  /// Queues what another holder says of the object's classes: joined (join()) to those recorded
  /// here. Nothing for an object not held when it is
  /// installed. As record() otherwise. Throws std::invalid_argument, queueing nothing, for a name
  /// longer than max_class_name.
  void learn(const ObjectId& id, const HeldClasses& classes);
  /// The classes of a held object; nothing for one not held, and nothing before the ledger is
  /// seeded. Waits as held() does.
  std::optional<HeldClasses> classes(const ObjectId& id) const;
  /// Whether a record here ever named a class or was of unknown class: from then an object with no
  /// record may be of any. Waits on nothing.
  bool names_classes() const noexcept { return _classed.load(std::memory_order_acquire); }
  // Journals and installs every queued change, in order. Waits on the
  // state device (the journal's fsync). Before the seed it only makes `classed`
  // durable when a class was named, so a walk begun again after a crash does not
  // take the object for one of its stored kind's class.
  void flush();
  // Replaces the record with what `snapshot` returns (sorted, unique),
  // marks it seeded and applies what was queued after the snapshot.
  // `snapshot` must drop the queued changes the snapshot already includes
  // (drop_queued() under the same lock it records under). Writes go on
  // meanwhile: their flushes leave the queue for the seed. Waits on the
  // state device.
  void seed(const std::function<std::vector<ObjectId>()>& snapshot);
  // Drops every queued change the snapshot includes: all but those of an object
  // whose classes one of them says, which the snapshot does not. Called from
  // within seed's snapshot. Waits on nothing.
  void drop_queued();
  // The record as installed now, and how many ids installs have marked not
  // held since open (a seed counts one, as it may drop any), read together.
  struct View {
    ObjectTrie::Snapshot records;
    uint64_t removals = 0;
  };
  View view() const;
  // The removals alone, without the lookup lock. Waits on nothing.
  uint64_t removals() const noexcept { return _removals.load(std::memory_order_acquire); }
  ObjectTrie::Stats stats() const;
  uint64_t size() const;
  // The objects/xx/yy directory the store's check against its disk resumes
  // at, kept across restarts. Single owner (that check).
  uint16_t verify_next() const noexcept { return _verify_next; }
  void set_verify_next(uint16_t);

 private:
  // A change as queued. What it makes of the record depends on the record, so that is worked
  // out as it is installed. `anew`: a put that found no object held.
  struct Queued {
    enum class Kind : uint8_t { removed, found, written, copied, learned };
    ObjectId id;
    Kind kind = Kind::found;
    HeldClasses classes;
    bool anew = false;
  };
  // Journals and installs what is queued, in order. `any_class`: an object found with no record may be of any class.
  void install_queued(bool any_class) DANNAN_REQUIRES(_flush_mutex);
  // Journals without the lookup lock: it touches only the trie's journal,
  // never the nodes or cache a lookup reads, and every journal write and
  // install happens under _flush_mutex, in order.
  void write_journal(std::span<const ObjectTrie::Change>) DANNAN_REQUIRES(_flush_mutex) DANNAN_NO_THREAD_SAFETY_ANALYSIS;

  const std::filesystem::path _dir;
  dannan::storage::FileSystem& _files;
  std::atomic_bool _seeded{false};
  // `classed` is on the disk: some record has named a class.
  std::atomic_bool _classed{false};
  // It was there when this ledger was opened: what a seed finds may be of any class.
  bool _classed_at_open = false;
  uint16_t _verify_next = 0;
  // Held across a flush (the journal's fsync), so journal writes and
  // installs keep the order the changes were queued in. Taken before
  // _trie_mutex.
  dannan::contract::IoMutex _flush_mutex DANNAN_ACQUIRED_BEFORE(_trie_mutex);
  // Held to read or install; a lookup may read a node from disk.
  mutable dannan::contract::IoMutex _trie_mutex;
  std::unique_ptr<ObjectTrie> _trie DANNAN_PT_GUARDED_BY(_trie_mutex);
  // Advanced under _trie_mutex with the install it counts.
  std::atomic<uint64_t> _removals{0};
  // Memory only; taken inside _flush_mutex, never with _trie_mutex.
  dannan::contract::Mutex _queue_mutex;
  std::vector<Queued> _queued DANNAN_GUARDED_BY(_queue_mutex);
  // A queued change names a class, or says that one is unknown.
  bool _queued_class DANNAN_GUARDED_BY(_queue_mutex) = false;
};

}  // namespace dagda::ledger
