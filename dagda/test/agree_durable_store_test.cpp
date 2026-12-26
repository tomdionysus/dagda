//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <boost/asio/io_context.hpp>
#include <cerrno>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dagda/agree/durable_store.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/test/fixtures/crypto.h"
#include "dagda/test/fixtures/ledger.h"
#include "dannan/agree/memory_store.h"
#include "dannan/net/codec.h"
#include "dannan/test/fixtures/sim/disk.h"

// The durable acceptor store (TODO/2026-12-01-acceptor-store.md), on Dannan's simulated
// disk: what it answers is MemoryStore's, and what it said it kept is there after a crash at
// any operation. Every case steps one io context by hand; nothing waits.

namespace dagda::agree {
namespace {

using dannan::agree::AcceptorState;
using dannan::agree::Ballot;
using dannan::agree::Bytes;
using dannan::agree::Held;
using dannan::agree::MemoryStore;
using dannan::agree::Name;
using dannan::agree::Slot;
using dannan::agree::SlotState;
using dannan::test::sim::Disk;
using dannan::test::sim::Random;
using Kept = dannan::agree::AcceptorStore::Kept;

const dannan::storage::Path root = "/state/agree/space";

Name name_of(const std::string& text) { return Name(text.begin(), text.end()); }

Ballot ballot(uint64_t counter) {
  Ballot out;
  out.counter = counter;
  out.node.bytes.fill(1);
  out.epoch.bytes.fill(2);
  return out;
}

// A delta is what to append; an empty one cannot be applied.
DurableStore::Codec appending() {
  return {{},
          [](const Bytes& value, const Bytes& delta) -> std::optional<Bytes> {
            if (delta.empty()) return std::nullopt;
            auto out = value;
            out.insert(out.end(), delta.begin(), delta.end());
            return out;
          },
          {}};  // no chain: Dannan 0.16.0's codec chain is not adopted
}

SlotState record_of(uint64_t version) {
  SlotState out;
  out.served = dannan::agree::ReplicaSet::of({ballot(1).node}, version);
  return out;
}

AcceptorState whole(uint64_t counter, Bytes value) {
  AcceptorState out;
  out.promised = out.accepted = out.changed_at = ballot(counter);
  out.ancestry = {ballot(counter), ballot(counter - 1)};
  out.value = std::move(value);
  return out;
}

Held held_of(uint64_t floor, std::vector<std::pair<std::string, AcceptorState>> states) {
  Held out;
  out.slot = record_of(1);
  out.floor = ballot(floor);
  for (auto& [name, state] : states) {
    out.names.push_back(name_of(name));
    out.states.push_back(std::move(state));
  }
  return out;
}

// Names in byte order, compared a byte at a time: GCC 14 inlines the standard comparison into a
// memcmp whose bound it then cannot prove, and stops the build (-Wstringop-overread).
struct ByBytes {
  bool operator()(const Name& a, const Name& b) const {
    const auto common = std::min(a.size(), b.size());
    for (size_t i = 0; i < common; ++i)
      if (a[i] != b[i]) return a[i] < b[i];
    return a.size() < b.size();
  }
};

// Everything one store holds, in a form two stores compare by.
struct Image {
  Ballot floor;
  std::map<Slot, std::pair<SlotState, std::map<Name, AcceptorState, ByBytes>>> slots;
  bool operator==(const Image&) const = default;
};

constexpr Slot slots = 3;

// The format, spelled out (build/durable-contract.md v2): it is what a disk holds, so the tests
// write and read it by hand. A segment's associated data, the key its salt gives, and a frame:
// its length, the nonce, the ciphertext, the tag.
Bytes segment_aad(uint64_t file) {
  dannan::net::Writer aad;
  const std::string label = "dagda/agree/1";
  aad.raw({reinterpret_cast<const uint8_t*>(label.data()), label.size()});
  aad.raw(domain::domain_v1.bytes);
  aad.raw(heads::space_id(domain::domain_v1, "space").bytes);
  aad.u64(file);
  return aad.data();
}
dannan::crypto::Secret file_key(const dannan::crypto::Suite& suite, dannan::storage::File& file, const Bytes& aad) {
  Bytes salt(16);
  EXPECT_EQ(file.read_at(0, salt).or_throw(), salt.size());
  return suite.kdf.derive(test::key_of(9)->bytes(), salt, aad, suite.frames.key_size());
}
Bytes sealed_frame(const dannan::crypto::Suite& suite, const dannan::crypto::Secret& key, const Bytes& aad, const Bytes& plain) {
  const auto nonce_size = suite.frames.nonce_size();
  dannan::net::Writer length;
  length.u32(static_cast<uint32_t>(nonce_size + plain.size() + suite.frames.tag_size()));
  Bytes frame = length.data();
  frame.resize(frame.size() + nonce_size + plain.size() + suite.frames.tag_size());
  const std::span<uint8_t> out(frame);
  suite.entropy.fill(out.subspan(4, nonce_size));
  suite.frames.seal_into(key.reveal(), out.subspan(4, nonce_size), plain, out.subspan(4 + nonce_size, plain.size()), aad,
                         out.subspan(4 + nonce_size + plain.size()));
  return frame;
}
// The plaintext of the frame at `at`, and where the next begins.
std::pair<Bytes, uint64_t> opened_frame(const dannan::crypto::Suite& suite, const dannan::crypto::Secret& key, const Bytes& aad, dannan::storage::File& file,
                                        uint64_t at) {
  Bytes word(4);
  EXPECT_EQ(file.read_at(at, word).or_throw(), 4u);
  const uint64_t length = dannan::net::Reader(word).u32();
  Bytes envelope(static_cast<size_t>(length));
  EXPECT_EQ(file.read_at(at + 4, envelope).or_throw(), envelope.size());
  const auto nonce_size = suite.frames.nonce_size();
  const auto tag_size = suite.frames.tag_size();
  Bytes plain(envelope.size() - nonce_size - tag_size);
  const std::span<const uint8_t> in(envelope);
  EXPECT_TRUE(suite.frames.open_into(key.reveal(), in.first(nonce_size), in.last(tag_size), in.subspan(nonce_size, plain.size()), plain, aad));
  return {plain, at + 4 + length};
}

// A disk under a cache that forgets: a failed sync marks what was written clean, so it is read back
// as if nothing had happened, a later sync succeeds and writes only what was written since, and a
// power cut takes the rest. Kept by the byte. Dannan's Disk drops it or keeps it dirty.
class ForgetfulCache final : public dannan::storage::FileSystem {
 public:
  using Path = dannan::storage::Path;
  template <class T>
  using Result = dannan::storage::Result<T>;

  explicit ForgetfulCache(Disk& disk) : _disk(disk) {}
  void fail_next_sync() { _fail = true; }
  // The nth directory sync from here fails, and nothing of it is durable.
  void fail_directory_sync(int nth) { _fail_directory = nth; }
  void power_cut() {
    _disk.crash(false);
    for (auto& [path, pages] : _files) {
      if (!_disk.stat(path)) continue;
      auto file = _disk.open(path, dannan::storage::OpenMode::writing()).or_throw();
      file->truncate(0).or_throw();
      file->write_at(0, pages.durable).or_throw();
      file->sync().or_throw();
      pages.dirty.assign(pages.durable.size(), false);
    }
  }

  Result<std::unique_ptr<dannan::storage::File>> open(const Path& path, dannan::storage::OpenMode mode) override {
    auto inner = _disk.open(path, mode);
    if (!inner) return inner.error();
    auto& pages = _files[path];
    if (mode.truncate) pages.dirty.clear();
    return std::unique_ptr<dannan::storage::File>(std::make_unique<Open>(*this, path, std::move(inner).value()));
  }
  Result<void> rename(const Path& from, const Path& to) override {
    auto done = _disk.rename(from, to);
    if (done) {
      _files[to] = std::move(_files[from]);
      _files.erase(from);
    }
    return done;
  }
  Result<void> link(const Path& from, const Path& to) override { return _disk.link(from, to); }
  Result<void> remove(const Path& path) override {
    _files.erase(path);
    return _disk.remove(path);
  }
  Result<std::vector<dannan::storage::Entry>> list(const Path& directory) override { return _disk.list(directory); }
  Result<dannan::storage::Entry> stat(const Path& path) override { return _disk.stat(path); }
  Result<void> make_directories(const Path& path, unsigned permissions) override { return _disk.make_directories(path, permissions); }
  Result<void> sync_directory(const Path& directory) override {
    if (_fail_directory > 0 && --_fail_directory == 0) return dannan::storage::Error{"sync", directory, EIO, dannan::storage::ErrorClass::io};
    return _disk.sync_directory(directory);
  }
  Result<void> sync_all(const Path& any_on_it) override { return _disk.sync_all(any_on_it); }
  Result<dannan::storage::Space> space(const Path& path) override { return _disk.space(path); }
  Result<std::unique_ptr<dannan::storage::Lock>> lock(const Path& path) override { return _disk.lock(path); }

 private:
  struct Pages {
    Bytes durable;
    // One for each byte of the file as it reads now.
    std::vector<bool> dirty;
  };
  class Open final : public dannan::storage::File {
   public:
    Open(ForgetfulCache& cache, Path path, std::unique_ptr<dannan::storage::File> inner) : _cache(cache), _path(std::move(path)), _inner(std::move(inner)) {}
    Result<size_t> read_at(uint64_t offset, std::span<uint8_t> into) override { return _inner->read_at(offset, into); }
    Result<size_t> write_at(uint64_t offset, std::span<const uint8_t> bytes) override {
      auto written = _inner->write_at(offset, bytes);
      if (!written) return written;
      auto& dirty = _cache._files[_path].dirty;
      if (dirty.size() < offset + bytes.size()) dirty.resize(offset + bytes.size(), false);
      std::fill_n(dirty.begin() + static_cast<std::ptrdiff_t>(offset), bytes.size(), true);
      return written;
    }
    Result<size_t> append(std::span<const uint8_t> bytes) override { return write_at(_inner->size().or_throw(), bytes); }
    Result<void> truncate(uint64_t size) override {
      auto done = _inner->truncate(size);
      if (done) _cache._files[_path].dirty.resize(size, false);
      return done;
    }
    Result<uint64_t> size() override { return _inner->size(); }
    Result<void> sync() override {
      auto& pages = _cache._files[_path];
      if (std::exchange(_cache._fail, false)) {
        pages.dirty.assign(pages.dirty.size(), false);
        return dannan::storage::Error{"sync", _path, EIO, dannan::storage::ErrorClass::io};
      }
      Bytes now(pages.dirty.size());
      if (_inner->read_at(0, now).or_throw() != now.size()) throw std::logic_error("the cache lost count of " + _path.string());
      pages.durable.resize(now.size(), 0);
      for (size_t i = 0; i < now.size(); ++i)
        if (pages.dirty[i]) pages.durable[i] = now[i];
      pages.dirty.assign(now.size(), false);
      return _inner->sync();
    }
    Result<void> close() override { return _inner->close(); }

   private:
    ForgetfulCache& _cache;
    const Path _path;
    std::unique_ptr<dannan::storage::File> _inner;
  };

  Disk& _disk;
  std::map<Path, Pages> _files;
  bool _fail = false;
  int _fail_directory = 0;
};

struct Rig {
  explicit Rig(uint64_t seed = 7, uint64_t capacity = std::numeric_limits<uint64_t>::max()) : random(seed), disk(random, capacity) {
    options.fresh = true;
    // Small, so a short run covers chunks, segments and compaction.
    options.chunk_bytes = 400;
    options.small_value_bytes = 64;
    options.segment_bytes = 3000;
    options.fold_links = 4;
    options.fold_bytes = 300;
  }

  void run() {
    io.restart();
    io.poll();
  }
  void open(uint8_t fill = 9) {
    store.reset();
    run();
    key = test::key_of(fill);
    store = std::make_unique<DurableStore>(DurableStore::Parts{*files, root, key, domain::domain_v1, "space", io.get_executor(), io.get_executor(),
                                                               dannan::status::ScopedLogger(sink, "agree"), *suite},
                                           appending(), options);
  }
  // The node-local key of the last open.
  std::shared_ptr<const domain::StorageKey> key;
  // Open as after a power cut: only what was durable remains.
  void crash_and_open(bool tear) {
    disk.crash(tear);
    open();
  }
  Kept keep(Slot slot, const Held& held) {
    std::optional<Kept> out;
    store->keep(slot, held, [&](Kept kept) { out = std::move(kept); });
    EXPECT_FALSE(out) << "answered inline";
    run();
    EXPECT_TRUE(out);
    return out.value_or(Kept{});
  }
  Held load(dannan::agree::AcceptorStore& from, Slot slot, std::vector<Name> names, bool every, bool values) {
    std::optional<Held> out;
    from.load(slot, names, every, values, [&](Held held) { out = std::move(held); });
    EXPECT_FALSE(out) << "answered inline";
    run();
    EXPECT_TRUE(out);
    return out.value_or(Held{});
  }
  // One of the three founding calls, answered as every completion is.
  DurableStore::Founding founded(const std::function<void(std::function<void(DurableStore::Founding)>)>& ask) {
    std::optional<DurableStore::Founding> out;
    ask([&](DurableStore::Founding answer) { out = std::move(answer); });
    EXPECT_FALSE(out) << "answered inline";
    run();
    EXPECT_TRUE(out);
    return out.value_or(DurableStore::Founding{});
  }
  DurableStore::Founding founding() {
    return founded([&](auto done) { store->founding(std::move(done)); });
  }
  DurableStore::Founding bind(const DurableStore::Token& act, const DurableStore::Token& opening) {
    return founded([&](auto done) { store->bind(act, opening, std::move(done)); });
  }
  DurableStore::Founding open_for(const DurableStore::Token& act) {
    return founded([&](auto done) { store->open_for(act, std::move(done)); });
  }
  // Someone else's file, so that `room` bytes are left of `capacity`.
  void fill_to(uint64_t capacity, uint64_t room) {
    auto file = disk.open("/somebody-else", dannan::storage::OpenMode::creating()).or_throw();
    file->write_at(0, Bytes(capacity - disk.used() - room)).or_throw();
  }
  AcceptorState state(const std::string& name, Slot slot = 0) { return load(*store, slot, {name_of(name)}, false, true).states.at(0); }
  Image image(dannan::agree::AcceptorStore& from) {
    Image out;
    for (Slot slot = 0; slot < slots; ++slot) {
      auto held = load(from, slot, {}, true, true);
      out.floor = held.floor;
      auto& at = out.slots[slot];
      at.first = held.slot;
      for (size_t i = 0; i < held.names.size(); ++i) at.second[held.names[i]] = held.states[i];
    }
    return out;
  }
  // One byte of a file changed, durably.
  void damage(const dannan::storage::Path& path, uint64_t offset) {
    auto file = disk.open(path, dannan::storage::OpenMode::writing()).or_throw();
    uint8_t byte = 0;
    ASSERT_EQ(file->read_at(offset, {&byte, 1}).or_throw(), 1u);
    byte ^= 0x55;
    file->write_at(offset, std::span<const uint8_t>(&byte, 1)).or_throw();
    file->sync().or_throw();
  }
  // Both copies of the note, so that only the log and the marker say what was synced.
  void tear_note() {
    for (const uint64_t at : {20, 4096 + 20})
      if (at < disk.stat(root / "note").or_throw().size) damage(root / "note", at);
  }
  std::vector<dannan::storage::Path> segments() {
    std::vector<dannan::storage::Path> out;
    for (const auto& entry : disk.list(root).or_throw())
      if (entry.name.ends_with(".seg")) out.push_back(root / entry.name);
    return out;
  }

  Random random;
  Disk disk;
  // What the store is given: the disk, or something over it.
  dannan::storage::FileSystem* files = &disk;
  test::CryptoRoot crypto;
  // What the store seals with: the node's suite, or something over it.
  const dannan::crypto::Suite* suite = &crypto.dannan();
  boost::asio::io_context io;
  std::shared_ptr<test::RecordingSink> sink = std::make_shared<test::RecordingSink>();
  DurableStoreOptions options;
  std::unique_ptr<DurableStore> store;
};

// A run of keeps an acceptor could be given, every kind of state among them, drawn from a
// seed and from what the model holds.
struct Script {
  explicit Script(uint64_t seed) : random(seed), model(io.get_executor(), true, appending()) {}

  std::pair<Slot, Held> next() {
    const auto slot = static_cast<Slot>(random.below(slots));
    ++counter;
    Held held;
    held.slot = record_of(1 + random.below(3));
    held.floor = ballot(counter / 10 + 1);
    const auto first = random.below(6);
    const auto count = 1 + random.below(3);
    for (uint64_t i = 0; i < count; ++i) {
      const auto name = name_of("name-" + std::to_string((first + i) % 6));
      const auto before = model.state(slot, name);
      held.names.push_back(name);
      held.states.push_back(state(before));
    }
    return {slot, std::move(held)};
  }
  Kept apply(Slot slot, const Held& held) {
    Kept out;
    model.keep(slot, held, [&](Kept kept) { out = std::move(kept); });
    io.restart();
    io.poll();
    return out;
  }

  AcceptorState state(const std::optional<AcceptorState>& before) {
    const auto kind = random.below(10);
    if (kind == 0) return {};
    Bytes bytes(random.below(random.one_in(4) ? 1500 : 120));
    for (auto& byte : bytes) byte = static_cast<uint8_t>(random.next());
    auto out = whole(counter + 1, std::move(bytes));
    if (kind <= 3) {
      // A promise: the value held stays.
      out.value.reset();
      out.has_value = before && before->has_value;
      if (before) out.accepted = before->accepted;
    } else if (kind <= 7) {
      out.delta = std::move(*out.value);
      out.value.reset();
      out.has_value = true;
      out.base = before ? before->accepted : Ballot{};
      if (random.one_in(12)) out.base = ballot(counter + 1000);
    }
    return out;
  }

  Random random;
  boost::asio::io_context io;
  MemoryStore model;
  uint64_t counter = 1;
};

TEST(AgreeDurableStore, AnswersAsMemoryStoreDoesAcrossRestartsAndCompaction) {
  for (uint64_t seed = 1; seed <= 4; ++seed) {
    SCOPED_TRACE("seed " + std::to_string(seed));
    Rig rig(seed);
    rig.open();
    Script script(seed);
    for (int i = 0; i < 300; ++i) {
      SCOPED_TRACE("keep " + std::to_string(i));
      const auto [slot, held] = script.next();
      const auto expected = script.apply(slot, held);
      const auto got = rig.keep(slot, held);
      ASSERT_EQ(got.kept, expected.kept);
      ASSERT_EQ(got.need_whole, expected.need_whole);
      if (i % 37 == 36) rig.open();
      if (i % 10 == 9) {
        std::optional<Image> model;
        Image image;
        for (Slot s = 0; s < slots; ++s) {
          std::optional<Held> all;
          script.model.load(s, {}, true, true, [&](Held h) { all = std::move(h); });
          script.io.restart();
          script.io.poll();
          image.floor = all->floor;
          image.slots[s].first = all->slot;
          for (size_t n = 0; n < all->names.size(); ++n) image.slots[s].second[all->names[n]] = all->states[n];
        }
        ASSERT_TRUE(rig.image(*rig.store) == image);
      }
    }
    EXPECT_TRUE(rig.store->ready());
    EXPECT_GT(rig.segments().front().filename().string(), std::string("0000000000000001.seg")) << "nothing was compacted";
  }
}

// The power cut at every operation in turn: the store opens able to vote, holding every keep
// it answered for, and the one in flight whole or not at all.
TEST(AgreeDurableStore, KeepsWhatItAnsweredForAcrossACrashAtEveryOperation) {
  for (const bool tear : {false, true}) {
    for (uint64_t cut = 0;; ++cut) {
      SCOPED_TRACE("cut after " + std::to_string(cut) + (tear ? ", torn" : ""));
      Rig rig(cut + 1);
      Script script(3);
      rig.disk.cut_after(cut);
      std::optional<Image> before, after;
      bool cut_short = false;
      try {
        rig.open();
      } catch (const dannan::storage::StorageError&) {
        cut_short = true;
      }
      Rig replay(1);
      replay.open();
      before = replay.image(*replay.store);
      for (int i = 0; i < 45 && !cut_short; ++i) {
        const auto [slot, held] = script.next();
        const auto expected = script.apply(slot, held);
        (void)replay.keep(slot, held);
        after = replay.image(*replay.store);
        const auto got = rig.keep(slot, held);
        if (got.kept == expected.kept && !rig.disk.is_cut()) {
          before = after;
          continue;
        }
        if (got.kept) before = after;
        cut_short = true;
      }
      const bool finished = !cut_short && !rig.disk.is_cut();
      rig.crash_and_open(tear);
      ASSERT_TRUE(rig.store->ready());
      const auto found = rig.image(*rig.store);
      ASSERT_TRUE(found == *before || (after && found == *after));
      uint64_t files = 0;
      for (const auto& path : rig.segments()) files += rig.disk.stat(path).or_throw().size;
      ASSERT_EQ(files, rig.store->figures().file_bytes) << "a segment nothing reads was left on the disk";
      // And it goes on from there.
      ASSERT_TRUE(rig.keep(0, held_of(900, {{"later", whole(900, {1})}})).kept);
      rig.crash_and_open(tear);
      ASSERT_EQ(rig.state("later").value, Bytes{1});
      if (finished) break;
    }
  }
}

TEST(AgreeDurableStore, ASpaceNobodyCalledFreshWaitsToCatchUp) {
  Rig rig;
  rig.options.fresh = false;
  rig.open();
  EXPECT_FALSE(rig.store->ready());
  EXPECT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept) << "recovery keeps before the store may vote";
  // Half way through a recovery is not caught up, whatever the host says now.
  rig.options.fresh = true;
  rig.crash_and_open(false);
  EXPECT_FALSE(rig.store->ready());
  rig.store->caught_up();
  EXPECT_TRUE(rig.store->ready());
  rig.run();
  rig.options.fresh = false;
  rig.crash_and_open(false);
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("a").value, Bytes{1});
}

// Said by the note, and without it by the frames after the damage.
TEST(AgreeDurableStore, DamageBeforeASyncedKeepIsLostStateAndWhatIsLeftIsKept) {
  for (const bool noted : {true, false}) {
    SCOPED_TRACE(noted ? "noted" : "the note torn");
    Rig rig;
    rig.options.segment_bytes = 1 << 20;
    rig.open();
    ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
    const auto at = rig.store->figures().file_bytes;
    ASSERT_TRUE(rig.keep(0, held_of(1, {{"b", whole(3, {2})}})).kept);
    // More keeps than the few that writing it all again will take: their numbers are not used twice.
    for (uint64_t i = 0; i < 8; ++i) ASSERT_TRUE(rig.keep(0, held_of(1, {{"c", whole(4 + i, {3})}})).kept);
    rig.store.reset();
    rig.run();
    rig.damage(rig.segments().at(0), at + 50);
    if (!noted) rig.tear_note();
    rig.open();
    EXPECT_FALSE(rig.store->ready()) << "an acknowledged vote is gone";
    EXPECT_EQ(rig.state("a").value, Bytes{1});
    EXPECT_EQ(rig.state("b"), AcceptorState{});
    EXPECT_EQ(rig.state("c").value, Bytes{3});
    // Rewritten whole: once caught up, the old damage is not found again.
    rig.open();
    EXPECT_FALSE(rig.store->ready());
    rig.store->caught_up();
    rig.run();
    rig.open();
    EXPECT_TRUE(rig.store->ready());
    EXPECT_EQ(rig.state("c").value, Bytes{3});
  }
}

// Damage to the last keep reads as a write cut short by a crash; the note beside the log says it
// was synced. Its copies lie at 0 and 4096, written in turn.
TEST(AgreeDurableStore, DamageToTheLastSyncedKeepIsLostStateWhileEitherCopyOfTheNoteSaysSo) {
  struct Case {
    const char* what;
    std::vector<uint64_t> torn;
    bool ready;
  };
  // Keeps 1 and 3 are noted at 0, keep 2 at 4096: the newest is the copy at 0.
  for (const auto& [what, torn, ready] :
       {Case{"both whole", {}, false}, Case{"the older torn", {4096}, false}, Case{"the newest torn", {0}, true}, Case{"both torn", {0, 4096}, true}}) {
    SCOPED_TRACE(what);
    Rig rig;
    rig.options.segment_bytes = 1 << 20;
    rig.open();
    ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
    ASSERT_TRUE(rig.keep(0, held_of(1, {{"b", whole(3, {2})}})).kept);
    const auto at = rig.store->figures().file_bytes;
    ASSERT_TRUE(rig.keep(0, held_of(1, {{"c", whole(4, {3})}})).kept);
    rig.store.reset();
    rig.run();
    rig.damage(rig.segments().at(0), at + 50);
    for (const auto offset : torn) rig.damage(root / "note", offset + 20);
    rig.open();
    EXPECT_EQ(rig.store->ready(), ready);
    EXPECT_EQ(rig.state("a").value, Bytes{1});
    EXPECT_EQ(rig.state("b").value, Bytes{2});
    EXPECT_EQ(rig.state("c"), AcceptorState{});
    // Behind it once caught up, and the keeps that follow are noted above what was lost.
    rig.store->caught_up();
    ASSERT_TRUE(rig.keep(0, held_of(1, {{"d", whole(5, {4})}})).kept);
    rig.open();
    EXPECT_TRUE(rig.store->ready());
    EXPECT_EQ(rig.state("d").value, Bytes{4});
  }
}

TEST(AgreeDurableStore, ATornNoteAloneLosesNothing) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"b", whole(3, {2})}})).kept);
  rig.store.reset();
  rig.run();
  rig.damage(root / "note", 20);
  rig.damage(root / "note", 4096 + 20);
  rig.open();
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("a").value, Bytes{1});
  EXPECT_EQ(rig.state("b").value, Bytes{2});
}

TEST(AgreeDurableStore, ANoteWithoutItsLogIsLostStateWhateverTheHostSays) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  rig.store.reset();
  rig.run();
  for (const auto& path : rig.segments()) rig.disk.remove(path).or_throw();
  rig.disk.remove(root / "state").or_throw();
  ASSERT_TRUE(rig.options.fresh);
  rig.open();
  EXPECT_FALSE(rig.store->ready());
  rig.store->caught_up();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"b", whole(3, {2})}})).kept);
  rig.open();
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("b").value, Bytes{2});
}

TEST(AgreeDurableStore, AMissingSegmentIsLostState) {
  for (const bool newest : {false, true}) {
    Rig rig;
    rig.open();
    for (uint64_t i = 0; i < 8; ++i) ASSERT_TRUE(rig.keep(0, held_of(1, {{"n" + std::to_string(i), whole(i + 2, Bytes(700, 1))}})).kept);
    rig.store.reset();
    rig.run();
    const auto files = rig.segments();
    ASSERT_GT(files.size(), 1u);
    rig.disk.remove(newest ? files.back() : files.front()).or_throw();
    rig.tear_note();
    rig.disk.sync_directory(root).or_throw();
    rig.open();
    EXPECT_FALSE(rig.store->ready()) << (newest ? "newest" : "oldest");
  }
}

TEST(AgreeDurableStore, NothingIsTouchedUnderAnotherKey) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  EXPECT_THROW(rig.open(8), std::runtime_error);
  rig.open();
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("a").value, Bytes{1});
}

TEST(AgreeDurableStore, AFrameFromANewerVersionRefusesTheOpen) {
  Rig rig;
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  rig.store.reset();
  rig.run();
  const Bytes newer{99, 1, 2, 3};
  auto file = rig.disk.open(rig.segments().at(0), dannan::storage::OpenMode::writing()).or_throw();
  const auto aad = segment_aad(1);
  file->append(sealed_frame(*rig.suite, file_key(*rig.suite, *file, aad), aad, newer)).or_throw();
  file->sync().or_throw();
  const auto size = file->size().or_throw();
  EXPECT_THROW(rig.open(), std::runtime_error);
  EXPECT_EQ(rig.disk.stat(rig.segments().at(0)).or_throw().size, size) << "cut";
}

// Format 2 reserves Dannan 0.16.0's two slot floors in every slot record, after `promised`: the stamp
// floor (u64) and the forget floor (a ballot). This version keeps neither, so it writes both as zero
// and refuses a file that holds either, as a step back from a store that kept them would drop a floor
// without a word, and a lost floor is lost state. Where the floors begin in a keep's plaintext:
// version, kind, sequence, synced, then the slot and its record's two sets and promise.
size_t floors_at(const Bytes& keep) {
  dannan::net::Reader in(keep);
  EXPECT_EQ(in.u8(), 2u) << "format";
  EXPECT_EQ(in.u8(), 1u) << "kind";
  in.u64();
  in.u64();
  in.u32();
  for (int set = 0; set < 2; ++set) {
    if (in.u8() == 0) continue;
    in.u64();
    const auto count = in.u32();
    for (uint32_t i = 0; i < count; ++i) in.fixed<16>();
  }
  in.u64();
  in.fixed<16>();
  in.fixed<16>();
  return keep.size() - in.remaining();
}

struct LastKeep {
  Bytes plain;
  uint64_t at = 0;
};
LastKeep last_keep(Rig& rig, dannan::storage::File& file, const dannan::crypto::Secret& key, const Bytes& aad) {
  LastKeep out;
  const auto size = file.size().or_throw();
  for (uint64_t at = 16; at < size;) {
    auto [plain, next] = opened_frame(*rig.suite, key, aad, file, at);
    out = {std::move(plain), at};
    at = next;
  }
  return out;
}

// The store's last keep with `patch` applied to its plaintext, sealed again in its place.
void rewrite_last_keep(Rig& rig, const std::function<void(Bytes&)>& patch) {
  auto file = rig.disk.open(rig.segments().at(0), dannan::storage::OpenMode::writing()).or_throw();
  const auto aad = segment_aad(1);
  const auto key = file_key(*rig.suite, *file, aad);
  auto last = last_keep(rig, *file, key, aad);
  patch(last.plain);
  file->truncate(last.at).or_throw();
  file->append(sealed_frame(*rig.suite, key, aad, last.plain)).or_throw();
  file->sync().or_throw();
}

std::string refusal_of(Rig& rig) {
  try {
    rig.open();
  } catch (const std::runtime_error& error) {
    return error.what();
  }
  return "";
}

TEST(AgreeDurableStore, EverySlotRecordItWritesHoldsBothFloorsAsZero) {
  Rig rig;
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  rig.store.reset();
  rig.run();
  auto file = rig.disk.open(rig.segments().at(0), dannan::storage::OpenMode::reading()).or_throw();
  const auto aad = segment_aad(1);
  const auto last = last_keep(rig, *file, file_key(*rig.suite, *file, aad), aad);
  const auto at = floors_at(last.plain);
  ASSERT_LE(at + 8 + 40, last.plain.size());
  EXPECT_EQ(Bytes(last.plain.begin() + static_cast<std::ptrdiff_t>(at), last.plain.begin() + static_cast<std::ptrdiff_t>(at + 48)), Bytes(48, 0));
}

TEST(AgreeDurableStore, AFileHoldingAStampFloorIsRefusedByName) {
  Rig rig;
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  rig.store.reset();
  rig.run();
  const auto size = rig.disk.stat(rig.segments().at(0)).or_throw().size;
  rewrite_last_keep(rig, [](Bytes& plain) { plain[floors_at(plain) + 7] = 7; });
  const auto refusal = refusal_of(rig);
  EXPECT_NE(refusal.find("stamp floor"), std::string::npos) << refusal;
  EXPECT_NE(refusal.find("nothing was changed"), std::string::npos) << refusal;
  EXPECT_FALSE(rig.store) << "opened over a floor it would drop";
  EXPECT_EQ(rig.disk.stat(rig.segments().at(0)).or_throw().size, size) << "cut";
}

TEST(AgreeDurableStore, AFileHoldingAForgetFloorIsRefusedByName) {
  Rig rig;
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  rig.store.reset();
  rig.run();
  // The forget floor's node, past its counter.
  rewrite_last_keep(rig, [](Bytes& plain) { plain[floors_at(plain) + 8 + 8] = 1; });
  const auto refusal = refusal_of(rig);
  EXPECT_NE(refusal.find("forget floor"), std::string::npos) << refusal;
  EXPECT_NE(refusal.find("nothing was changed"), std::string::npos) << refusal;
  EXPECT_FALSE(rig.store) << "opened over a floor it would drop";
}

// Case 6: no frame is longer than max_frame_bytes (4 + 28 + 18 + chunk_bytes + 1 MiB), and the reader
// opens none that claims more, however much file follows. One in the tail is a write cut short.
TEST(AgreeDurableStore, AFrameOverTheBoundInTheTailIsCutAndNeverOpened) {
  Rig rig;
  rig.options.segment_bytes = 8 << 20;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  rig.store.reset();
  rig.run();
  auto file = rig.disk.open(rig.segments().at(0), dannan::storage::OpenMode::writing()).or_throw();
  const auto aad = segment_aad(1);
  const auto key = file_key(*rig.suite, *file, aad);
  const auto size = file->size().or_throw();
  // The last frame, again, under the next sequence (version 1, kind 1, sequence 8): it would be
  // read if it were not too long, and its body, padded past the bound, does not decode.
  Bytes last;
  for (uint64_t at = 16; at < size;) std::tie(last, at) = opened_frame(*rig.suite, key, aad, *file, at);
  ASSERT_GT(last.size(), 10u);
  dannan::net::Writer sequence;
  sequence.u64(dannan::net::Reader(std::span<const uint8_t>(last).subspan(2, 8)).u64() + 1);
  std::copy(sequence.data().begin(), sequence.data().end(), last.begin() + 2);
  last.resize(last.size() + (2 << 20));
  file->append(sealed_frame(*rig.suite, key, aad, last)).or_throw();
  file->sync().or_throw();
  ASSERT_NO_THROW(rig.open());
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("a").value, Bytes{1});
  EXPECT_EQ(rig.disk.stat(rig.segments().at(0)).or_throw().size, size) << "not cut";
}

// Case 4: a keep's pieces are checked against the frames replay read, at open: each names a frame
// read, with the same length, and lies inside it. A frame of the wrong length where a piece points is
// a value that is gone: the name is forgotten, and the store has lost state.
TEST(AgreeDurableStore, APieceThatDisagreesWithItsFrameIsLostStateAtOpen) {
  Rig rig;
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"big", whole(2, Bytes(1000, 7))}})).kept);
  rig.store.reset();
  rig.run();
  auto file = rig.disk.open(rig.segments().at(0), dannan::storage::OpenMode::writing()).or_throw();
  const auto aad = segment_aad(1);
  const auto key = file_key(*rig.suite, *file, aad);
  const auto size = file->size().or_throw();
  std::vector<std::pair<uint64_t, Bytes>> frames;
  for (uint64_t at = 16; at < size;) {
    auto [plain, next] = opened_frame(*rig.suite, key, aad, *file, at);
    frames.emplace_back(at, std::move(plain));
    at = next;
  }
  // The last chunk, then the keep.
  ASSERT_GE(frames.size(), 3u);
  const auto chunk = frames[frames.size() - 2];
  const auto keep_at = frames.back().first;
  Bytes keep(static_cast<size_t>(size - keep_at));
  ASSERT_EQ(file->read_at(keep_at, keep).or_throw(), keep.size());
  auto longer = chunk.second;
  longer.push_back(0);
  file->truncate(chunk.first).or_throw();
  file->append(sealed_frame(*rig.suite, key, aad, longer)).or_throw();
  file->append(keep).or_throw();
  file->sync().or_throw();
  ASSERT_NO_THROW(rig.open());
  EXPECT_FALSE(rig.store->ready()) << "a piece that names a frame of another length was taken as whole";
  EXPECT_FALSE(rig.store->figures().failed);
}

// Its frames are sealed under keys of their own, each drawn from the node-local key with a salt
// of its own file, so none is a seal under the root (the nonce finding): the store counts them
// in its figures, and the root's count is untouched.
TEST(AgreeDurableStore, CountsItsSealsInItsFiguresAndNoneOnTheRoot) {
  Rig rig;
  rig.open();
  const auto opened = rig.store->figures().seals;
  EXPECT_GT(opened, 0u) << "the marker is a seal";
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  ASSERT_TRUE(rig.keep(0, held_of(2, {{"b", whole(3, {2})}})).kept);
  EXPECT_GE(rig.store->figures().seals, opened + 2);
  EXPECT_EQ(rig.key->seals(), 0u);
}

// fresh is the host's word, and a wrong one loses committed writes silently but for this: whenever
// it is honoured, a WARN names the directory and the space. Not honoured, nothing is said of it.
TEST(AgreeDurableStore, AFreshStoreThatVotesAtOnceSaysSo) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.store->ready());
  const auto said = [&] { return rig.sink->count(dannan::status::LogLevel::warn, "fresh"); };
  EXPECT_EQ(said(), 1u);
  EXPECT_EQ(rig.sink->count(dannan::status::LogLevel::warn, root.string()), 1u) << "the directory is not named";
  EXPECT_EQ(rig.sink->count(dannan::status::LogLevel::warn, "\"space\""), 1u) << "the space is not named";
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  // Files found: fresh is not honoured, and not spoken of.
  rig.open();
  EXPECT_EQ(said(), 1u);
  Rig other;
  other.options.fresh = false;
  other.open();
  EXPECT_FALSE(other.store->ready());
  EXPECT_EQ(other.sink->count(dannan::status::LogLevel::warn, "fresh"), 0u);
}

// Keeps waiting for the disk hold at most max_queued_bytes of values; one past it is refused, the
// store unharmed, and those before it are kept.
TEST(AgreeDurableStore, AKeepPastTheQueuedBytesIsRefusedAndTheStoreGoesOn) {
  Rig rig;
  rig.options.max_queued_bytes = 2000;
  rig.open();
  std::vector<std::optional<Kept>> got(3);
  for (size_t i = 0; i < got.size(); ++i)
    rig.store->keep(0, held_of(1, {{"v" + std::to_string(i), whole(2, Bytes(1000, static_cast<uint8_t>(i)))}}),
                    [&, i](Kept kept) { got[i] = std::move(kept); });
  EXPECT_FALSE(got[2]) << "answered inline";
  rig.run();
  ASSERT_TRUE(got[0] && got[1] && got[2]);
  EXPECT_TRUE(got[0]->kept);
  EXPECT_TRUE(got[1]->kept);
  EXPECT_FALSE(got[2]->kept) << "the queue held more than max_queued_bytes";
  EXPECT_TRUE(rig.store->ready());
  EXPECT_FALSE(rig.store->figures().failed);
  // Asked again, once the queue has drained, it is kept.
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"v2", whole(2, Bytes(1000, 2))}})).kept);
  // One keep alone is never refused for it, however long.
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"long", whole(2, Bytes(5000, 3))}})).kept);
}

// The writer's side of the bound: a keep whose frame would be longer than max_frame_bytes is
// refused, and the store is unharmed.
TEST(AgreeDurableStore, AKeepWhoseFrameWouldPassTheBoundIsRefused) {
  Rig rig;
  rig.options.segment_bytes = 8 << 20;
  rig.open();
  std::vector<std::pair<std::string, AcceptorState>> many;
  for (int i = 0; i < 20000; ++i) many.emplace_back("name-" + std::to_string(i), whole(2, Bytes(60, static_cast<uint8_t>(i))));
  const auto got = rig.keep(0, held_of(1, std::move(many)));
  EXPECT_FALSE(got.kept) << "a frame past the bound was written";
  ASSERT_TRUE(rig.store->ready());
  EXPECT_FALSE(rig.store->figures().failed);
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  rig.open();
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("a").value, Bytes{1});
  EXPECT_FALSE(rig.state("name-0").value.has_value());
}

TEST(AgreeDurableStore, AFailedSyncStopsItUntilItIsOpenedAgain) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  rig.disk.fail_syncs_one_in(1);
  const auto refused = rig.keep(0, held_of(1, {{"b", whole(3, {2})}}));
  EXPECT_FALSE(refused.kept);
  EXPECT_TRUE(refused.need_whole.empty());
  EXPECT_FALSE(rig.store->ready());
  EXPECT_TRUE(rig.store->figures().failed);
  rig.disk.fail_syncs_one_in(0);
  EXPECT_FALSE(rig.keep(0, held_of(1, {{"c", whole(4, {3})}})).kept) << "the file is unknown after a failed sync";
  rig.store->caught_up();
  EXPECT_FALSE(rig.store->ready()) << "catching up does not mend the file";
  rig.run();
  rig.crash_and_open(true);
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("a").value, Bytes{1});
  EXPECT_EQ(rig.state("c"), AcceptorState{});
}

// Not only a disk that fails every sync: one that fails once and then says all is well has still
// dropped what it was given, or may have. Opened again in the same boot, what is read from the
// cache is made durable before it is answered from.
TEST(AgreeDurableStore, OneFailedSyncAmongGoodOnesStopsItAndWhatTheNextOpenReadsIsDurable) {
  int read_back = 0;
  for (uint64_t seed = 1; seed <= 60; ++seed) {
    SCOPED_TRACE(seed);
    Rig rig(seed);
    rig.open();
    ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
    rig.disk.fail_syncs_one_in(2);
    uint64_t i = 0;
    while (rig.keep(0, held_of(1, {{"n" + std::to_string(i), whole(i + 3, Bytes(700, 2))}})).kept) ASSERT_LT(++i, 100u);
    rig.disk.fail_syncs_one_in(0);
    EXPECT_FALSE(rig.store->ready());
    EXPECT_TRUE(rig.store->figures().failed);
    rig.open();
    ASSERT_TRUE(rig.store->ready());
    const auto before = rig.image(*rig.store);
    if (before.slots.at(0).second.contains(name_of("n" + std::to_string(i)))) ++read_back;
    rig.crash_and_open(false);
    ASSERT_TRUE(rig.store->ready());
    EXPECT_TRUE(rig.image(*rig.store) == before) << "answered from what was not durable";
    EXPECT_EQ(rig.state("a").value, Bytes{1});
    for (uint64_t k = 0; k < i; ++k) EXPECT_EQ(rig.state("n" + std::to_string(k)).value, Bytes(700, 2));
  }
  EXPECT_GT(read_back, 0) << "no refused keep was ever still in the cache";
}

// Opened again in the same boot after a failed sync, the store reads a keep it refused, and may
// answer from it: a vote told is a vote kept, whatever the cache has forgotten to write.
TEST(AgreeDurableStore, WhatAnOpenReadsAfterAFailedSyncOutlivesAPowerCut) {
  for (const bool open_fails_too : {false, true}) {
    SCOPED_TRACE(open_fails_too ? "the open's own sync fails first" : "the open's sync succeeds");
    Rig rig;
    ForgetfulCache cache(rig.disk);
    rig.files = &cache;
    rig.options.segment_bytes = 1 << 20;
    rig.open();
    ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
    cache.fail_next_sync();
    ASSERT_FALSE(rig.keep(0, held_of(1, {{"b", whole(3, Bytes(1500, 2))}})).kept);
    if (open_fails_too) {
      cache.fail_next_sync();
      EXPECT_THROW(rig.open(), dannan::storage::StorageError) << "a sync that failed was not the end of it";
    }
    rig.open();
    ASSERT_TRUE(rig.store->ready());
    ASSERT_EQ(rig.state("b").value, Bytes(1500, 2)) << "the cache no longer holds it, and this shows nothing";
    cache.power_cut();
    rig.open();
    EXPECT_TRUE(rig.store->ready());
    EXPECT_EQ(rig.state("b").value, Bytes(1500, 2)) << "told, and then forgotten";
    EXPECT_EQ(rig.state("a").value, Bytes{1});
    rig.store.reset();
    rig.run();
  }
}

// A process that dies between the marker's rename and the directory's sync leaves a name the next
// start reads and no disk is bound to keep: without a sync of its own there, a power cut brings the
// marker before it back, beside a segment it does not know, and the store takes that for a loss.
TEST(AgreeDurableStore, AMarkerReadAtOpenOutlivesAPowerCut) {
  Rig rig;
  ForgetfulCache cache(rig.disk);
  rig.files = &cache;
  rig.options.segment_bytes = 1000;
  rig.options.chunk_bytes = 4096;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, Bytes(1500, 1))}})).kept);
  const auto before = rig.segments().size();
  // The next keep starts a segment: its own directory sync, then the marker's.
  cache.fail_directory_sync(2);
  ASSERT_FALSE(rig.keep(0, held_of(1, {{"b", whole(3, {2})}})).kept);
  ASSERT_EQ(rig.segments().size(), before + 1);
  rig.open();
  ASSERT_TRUE(rig.store->ready());
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"c", whole(4, {3})}})).kept);
  rig.files = &rig.disk;
  rig.crash_and_open(false);
  EXPECT_TRUE(rig.store->ready()) << "every keep is there, and the store took it for a loss";
  EXPECT_EQ(rig.state("a").value, Bytes(1500, 1));
  EXPECT_EQ(rig.state("c").value, Bytes{3});
}

// A disk may write the end of a batch and not its beginning. Never vouched for, all of it goes: a
// frame left there would stand in the way of those that follow.
TEST(AgreeDurableStore, ABatchWithAHoleInItIsCutWhole) {
  Rig rig;
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  const auto at = rig.store->figures().file_bytes;
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"pieces", whole(3, Bytes(1500, 2))}})).kept);
  rig.store.reset();
  rig.run();
  rig.damage(rig.segments().at(0), at + 50);
  rig.tear_note();
  rig.open();
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("pieces"), AcceptorState{});
  for (uint64_t i = 0; i < 3; ++i) {
    const auto name = "n" + std::to_string(i);
    ASSERT_TRUE(rig.keep(0, held_of(1, {{name, whole(i + 4, {3})}})).kept);
    rig.crash_and_open(false);
    ASSERT_TRUE(rig.store->ready());
    EXPECT_EQ(rig.state(name).value, Bytes{3});
    EXPECT_EQ(rig.state("a").value, Bytes{1});
  }
}

TEST(AgreeDurableStore, AFrameAfterOnesWrittenLaterIsLostState) {
  Rig rig;
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  Bytes first(static_cast<size_t>(rig.store->figures().file_bytes));
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"b", whole(3, {2})}})).kept);
  rig.store.reset();
  rig.run();
  {
    auto file = rig.disk.open(rig.segments().at(0), dannan::storage::OpenMode::writing()).or_throw();
    ASSERT_EQ(file->read_at(0, first).or_throw(), first.size());
    file->append(first).or_throw();
    file->sync().or_throw();
  }
  rig.open();
  EXPECT_FALSE(rig.store->ready());
  EXPECT_EQ(rig.state("a").value, Bytes{1});
  EXPECT_EQ(rig.state("b").value, Bytes{2});
}

// The marker alone put back from a backup: the segments after it are not its own.
TEST(AgreeDurableStore, AnOlderMarkerIsLostState) {
  Rig rig;
  rig.open();
  uint64_t i = 0;
  const auto keep_until = [&](size_t files) {
    while (rig.segments().size() < files) {
      ASSERT_TRUE(rig.keep(0, held_of(1, {{"n" + std::to_string(i), whole(i + 2, Bytes(700, 1))}})).kept);
      ASSERT_LT(++i, 50u);
    }
  };
  keep_until(2);
  Bytes older(static_cast<size_t>(rig.disk.stat(root / "state").or_throw().size));
  ASSERT_EQ(rig.disk.open(root / "state", dannan::storage::OpenMode::reading()).or_throw()->read_at(0, older).or_throw(), older.size());
  keep_until(3);
  rig.store.reset();
  rig.run();
  {
    auto file = rig.disk.open(root / "state", dannan::storage::OpenMode::writing()).or_throw();
    file->truncate(0).or_throw();
    file->write_at(0, older).or_throw();
    file->sync().or_throw();
  }
  rig.open();
  EXPECT_FALSE(rig.store->ready());
  for (uint64_t k = 0; k < i; ++k) EXPECT_EQ(rig.state("n" + std::to_string(k)).value, Bytes(700, 1));
}

// Keeps refused together use their sequences again, so a frame of theirs left in the file would
// follow the next keep's, if that is as long as the first of them was.
TEST(AgreeDurableStore, NothingOfARefusedBatchFollowsTheNextKeep) {
  constexpr uint64_t capacity = 1 << 20;
  const dannan::storage::Path other = "/somebody-else";
  Rig rig(7, capacity);
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"kept", whole(2, {1})}})).kept);
  const auto before = rig.segments().size();
  {
    auto file = rig.disk.open(other, dannan::storage::OpenMode::creating()).or_throw();
    file->write_at(0, Bytes(capacity - rig.disk.used() - 1800)).or_throw();
  }
  constexpr int together = 12;
  int refused = 0;
  for (int i = 0; i < together; ++i)
    rig.store->keep(0, held_of(1, {{"n" + std::to_string(i + 10), whole(3, Bytes(200, 2))}}), [&](Kept kept) { refused += kept.kept ? 0 : 1; });
  rig.run();
  ASSERT_EQ(refused, together) << "they were not one batch";
  ASSERT_TRUE(rig.store->ready());
  rig.disk.remove(other).or_throw();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"n10", whole(3, Bytes(200, 3))}})).kept);
  ASSERT_EQ(rig.segments().size(), before);
  rig.open();
  ASSERT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("n10").value, Bytes(200, 3));
  for (int i = 1; i < together; ++i) EXPECT_FALSE(rig.state("n" + std::to_string(i + 10)).has_value) << i << " was refused, and is kept";
}

// The disk filled by somebody else to within `room` bytes, before a keep that rolls a segment, one
// that does not, and one that sets off compaction.
TEST(AgreeDurableStore, AFullDiskRefusesTheKeepAndNothingElse) {
  constexpr uint64_t capacity = 1 << 20;
  const dannan::storage::Path other = "/somebody-else";
  const Bytes late(900, 9);
  for (const bool reopened : {false, true}) {
    uint64_t refused = 0;
    for (uint64_t already = 0; already <= 12; ++already) {
      for (uint64_t room = 0;; room += 150) {
        SCOPED_TRACE(std::to_string(already) + " keeps, " + std::to_string(room) + " bytes free" + (reopened ? ", reopened" : ""));
        Rig rig(7, capacity);
        rig.open();
        for (uint64_t i = 0; i < already; ++i)
          ASSERT_TRUE(rig.keep(0, held_of(1, {{i % 2 == 0 ? "even" : "odd", whole(i + 2, Bytes(700, static_cast<uint8_t>(i)))}})).kept);
        const auto before = rig.image(*rig.store);
        {
          auto file = rig.disk.open(other, dannan::storage::OpenMode::creating()).or_throw();
          file->write_at(0, Bytes(capacity - rig.disk.used() - room)).or_throw();
        }
        const auto got = rig.keep(0, held_of(1, {{"late", whole(50, late)}}));
        EXPECT_TRUE(got.need_whole.empty());
        ASSERT_TRUE(rig.store->ready()) << "still votes";
        ASSERT_FALSE(rig.store->figures().failed);
        if (!got.kept) {
          ASSERT_TRUE(rig.image(*rig.store) == before) << "something of a refused keep is seen";
        }
        if (reopened) {
          // With the disk as full as it was.
          rig.open();
          ASSERT_TRUE(rig.store->ready());
          if (!got.kept) {
            ASSERT_TRUE(rig.image(*rig.store) == before);
          }
        }
        // Room again: it goes on, and a crash finds no gap where the refused keep was.
        rig.disk.remove(other).or_throw();
        ASSERT_TRUE(rig.keep(0, held_of(1, {{"later", whole(60, {1})}})).kept);
        rig.crash_and_open(false);
        ASSERT_TRUE(rig.store->ready());
        auto after = rig.image(*rig.store);
        EXPECT_EQ(after.slots[0].second.at(name_of("later")).value, Bytes{1});
        after.slots[0].second.erase(name_of("later"));
        if (got.kept) {
          EXPECT_EQ(after.slots[0].second.at(name_of("late")).value, late);
          after.slots[0].second.erase(name_of("late"));
        }
        ASSERT_TRUE(after.slots[0].second == before.slots.at(0).second);
        if (got.kept) break;
        ++refused;
      }
    }
    EXPECT_GT(refused, 26u) << "the disk was never full part way through a keep";
  }
}

TEST(AgreeDurableStore, ALongValueIsKeptInPiecesAndOnePastTheLimitIsRefusedWhole) {
  Rig rig;
  rig.options.max_value_bytes = 5000;
  rig.open();
  Bytes value(5000);
  for (size_t i = 0; i < value.size(); ++i) value[i] = static_cast<uint8_t>(i * 7);
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"long", whole(2, value)}})).kept);
  rig.crash_and_open(false);
  EXPECT_EQ(rig.state("long").value, value);
  value.push_back(1);
  const auto refused = rig.keep(0, held_of(1, {{"beside", whole(3, {1})}, {"longer", whole(3, value)}}));
  EXPECT_FALSE(refused.kept);
  EXPECT_TRUE(refused.need_whole.empty()) << "sending it whole would not help";
  EXPECT_EQ(rig.state("beside"), AcceptorState{});
  // A delta that would pass the limit is refused the same.
  auto grown = whole(3, {});
  grown.value.reset();
  grown.has_value = true;
  grown.delta = Bytes{1};
  grown.base = ballot(2);
  EXPECT_FALSE(rig.keep(0, held_of(1, {{"long", grown}})).kept);
  EXPECT_TRUE(rig.store->ready());
}

TEST(AgreeDurableStore, KeepsThatArriveTogetherShareASync) {
  Rig rig;
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  int kept = 0;
  for (uint64_t i = 0; i < 50; ++i)
    rig.store->keep(0, held_of(1, {{"n" + std::to_string(i), whole(i + 2, {1})}}), [&](Kept answer) { kept += answer.kept ? 1 : 0; });
  rig.run();
  EXPECT_EQ(kept, 50);
  EXPECT_EQ(rig.store->figures().keeps, 50u);
  EXPECT_EQ(rig.store->figures().syncs, 1u);
}

TEST(AgreeDurableStore, TheFloorOnlyRises) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(9, {{"a", whole(2, {1})}})).kept);
  ASSERT_TRUE(rig.keep(1, held_of(4, {{"b", whole(3, {1})}})).kept);
  EXPECT_EQ(rig.load(*rig.store, 0, {}, false, false).floor, ballot(9));
  rig.open();
  EXPECT_EQ(rig.load(*rig.store, 0, {}, false, false).floor, ballot(9));
}

// Every keep holds the floor, so only a store whose keeps are damaged or gone needs the marker's.
TEST(AgreeDurableStore, TheFloorOutlivesTheKeepsThatHeldIt) {
  Rig rig;
  rig.open();
  for (uint64_t i = 0; i < 8; ++i) ASSERT_TRUE(rig.keep(0, held_of(9, {{"n" + std::to_string(i), whole(i + 2, Bytes(700, 1))}})).kept);
  rig.store.reset();
  rig.run();
  ASSERT_GT(rig.segments().size(), 1u);
  for (const auto& path : rig.segments()) rig.disk.remove(path).or_throw();
  rig.disk.sync_directory(root).or_throw();
  rig.open();
  EXPECT_FALSE(rig.store->ready());
  EXPECT_EQ(rig.load(*rig.store, 0, {}, false, false).floor, ballot(9));
}

TEST(AgreeDurableStore, ItsFilesStayInProportionToWhatTheyHold) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.keep(1, held_of(1, {{"cold", whole(2, Bytes(900, 5))}})).kept);
  for (uint64_t i = 0; i < 400; ++i) ASSERT_TRUE(rig.keep(0, held_of(1, {{"hot", whole(i + 3, Bytes(500, static_cast<uint8_t>(i)))}})).kept);
  const auto figures = rig.store->figures();
  EXPECT_LE(figures.file_bytes, 2 * figures.live_bytes + 2 * rig.options.segment_bytes);
  EXPECT_EQ(figures.names, 2u);
  rig.crash_and_open(false);
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("cold", 1).value, Bytes(900, 5));
  EXPECT_EQ(rig.state("hot").accepted, ballot(402));
}

TEST(AgreeDurableStore, PagesASlotInTheOrderOfItsNames) {
  Rig rig;
  rig.open();
  for (const auto* name : {"d", "b", "a", "e", "c"}) ASSERT_TRUE(rig.keep(0, held_of(1, {{name, whole(2, Bytes(100, 1))}})).kept);
  auto promised = whole(3, {});
  promised.value.reset();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"aa-promised-only", promised}})).kept);
  const auto page = [&](std::optional<std::string> after, DurableStore::PageBounds bounds) {
    std::optional<std::optional<DurableStore::Page>> out;
    rig.store->page(0, after ? std::optional(name_of(*after)) : std::nullopt, bounds, [&](std::optional<DurableStore::Page> found) { out = std::move(found); });
    rig.run();
    std::string names;
    for (const auto& [name, state] : out.value().value().names) {
      names += std::string(name.begin(), name.end());
      EXPECT_EQ(state.value.has_value(), bounds.values);
      EXPECT_TRUE(state.has_value);
    }
    return names + (out->value().more ? "+" : "");
  };
  EXPECT_EQ(page(std::nullopt, {}), "abcde");
  EXPECT_EQ(page(std::nullopt, {.names = 2}), "ab+");
  EXPECT_EQ(page("b", {.names = 2}), "cd+");
  EXPECT_EQ(page("bb", {}), "cde") << "resumes after a name it does not hold";
  EXPECT_EQ(page(std::nullopt, {.value_bytes = 250}), "ab+");
  EXPECT_EQ(page(std::nullopt, {.value_bytes = 10}), "a+") << "a value past the bound comes alone";
  EXPECT_EQ(page("e", {}), "");
  EXPECT_EQ(page(std::nullopt, {.names = 9, .value_bytes = 10, .values = false}), "abcde");
}

// What a recovering node asks its peers for: a name left out is a vote forgotten.
TEST(AgreeDurableStore, ListsEveryNameWithAnyStateThoughItHoldsNoValue) {
  Rig rig;
  rig.open();
  AcceptorState promised;
  promised.promised = ballot(5);
  auto removed = whole(3, {});
  removed.value.reset();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"held", whole(2, Bytes(100, 1))}, {"promised", promised}, {"removed", removed}})).kept);
  for (const bool reopened : {false, true}) {
    SCOPED_TRACE(reopened ? "reopened" : "as kept");
    if (reopened) rig.crash_and_open(false);
    const auto all = rig.load(*rig.store, 0, {}, true, false);
    ASSERT_EQ(all.names, (std::vector<Name>{name_of("held"), name_of("promised"), name_of("removed")}));
    EXPECT_TRUE(all.states.at(0).has_value);
    EXPECT_FALSE(all.states.at(0).value) << "values were not asked for";
    EXPECT_EQ(all.states.at(1), promised);
    EXPECT_EQ(all.states.at(2), removed);
  }
}

TEST(AgreeDurableStore, AValueThatWillNotReadBackIsNeverCalledAbsent) {
  Rig rig;
  rig.options.segment_bytes = 1 << 20;
  rig.open();
  const auto at = rig.store->figures().file_bytes;
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, Bytes(300, 1))}})).kept);
  rig.damage(rig.segments().at(0), at + 200);
  const auto state = rig.state("a");
  EXPECT_TRUE(state.has_value);
  EXPECT_FALSE(state.value);
  EXPECT_EQ(state.promised, ballot(2)) << "the promise still holds";
  EXPECT_FALSE(rig.store->ready());
}

TEST(AgreeDurableStore, TwoStoresCannotShareADirectory) {
  Rig rig;
  rig.open();
  EXPECT_THROW(DurableStore(DurableStore::Parts{rig.disk, root, test::key_of(9), domain::domain_v1, "space", rig.io.get_executor(), rig.io.get_executor(),
                                                test::quiet_logger(), rig.crypto.dannan()}),
               dannan::storage::StorageError);
}

TEST(AgreeDurableStore, AKeepQueuedWhenItIsDestroyedStillFinishes) {
  Rig rig;
  rig.open();
  std::optional<Kept> answer;
  rig.store->keep(0, held_of(1, {{"a", whole(2, {1})}}), [&](Kept kept) { answer = std::move(kept); });
  rig.store.reset();
  rig.run();
  ASSERT_TRUE(answer);
  EXPECT_TRUE(answer->kept);
  rig.open();
  EXPECT_EQ(rig.state("a").value, Bytes{1});
}

TEST(AgreeDurableStore, GivesEverySlotsRecord) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.keep(2, held_of(1, {})).kept);
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  rig.open();
  std::optional<std::vector<std::pair<Slot, SlotState>>> out;
  rig.store->records([&](auto found) { out = std::move(found); });
  rig.run();
  ASSERT_TRUE(out);
  ASSERT_EQ(out->size(), 2u);
  EXPECT_EQ(out->at(0), (std::pair<Slot, SlotState>{0, record_of(1)}));
  EXPECT_EQ(out->at(1), (std::pair<Slot, SlotState>{2, record_of(1)}));
}

// The node's suite with its AEAD and KDF counted: what the store asks of them.
class CountingSuite {
 public:
  explicit CountingSuite(const dannan::crypto::Suite& inner)
      : _frames(inner.frames, seals, opens), _kdf(inner.kdf, derives), suite{inner.entropy, inner.exchange, inner.identity, inner.verifier,     _frames,
                                                                             _kdf,          inner.mac,      inner.hash,     inner.certificates, inner.passwords,
                                                                             inner.tls,     inner.kdf_v1} {}

  std::atomic<size_t> seals{0};
  std::atomic<size_t> opens{0};
  std::atomic<size_t> derives{0};

 private:
  class Frames final : public dannan::crypto::Aead {
   public:
    Frames(const dannan::crypto::Aead& inner, std::atomic<size_t>& seals, std::atomic<size_t>& opens) : _inner(inner), _seals(seals), _opens(opens) {}
    dannan::crypto::AlgorithmId id() const noexcept override { return _inner.id(); }
    size_t key_size() const noexcept override { return _inner.key_size(); }
    size_t nonce_size() const noexcept override { return _inner.nonce_size(); }
    size_t tag_size() const noexcept override { return _inner.tag_size(); }
    dannan::crypto::Bytes seal(std::span<const uint8_t> key, std::span<const uint8_t> nonce, std::span<const uint8_t> plaintext,
                               std::span<const uint8_t> aad) const override {
      ++_seals;
      return _inner.seal(key, nonce, plaintext, aad);
    }
    std::optional<dannan::crypto::Secret> open(std::span<const uint8_t> key, std::span<const uint8_t> nonce, std::span<const uint8_t> sealed,
                                               std::span<const uint8_t> aad) const override {
      ++_opens;
      return _inner.open(key, nonce, sealed, aad);
    }
    void seal_into(std::span<const uint8_t> key, std::span<const uint8_t> nonce, std::span<const uint8_t> in, std::span<uint8_t> out,
                   std::span<const uint8_t> aad, std::span<uint8_t> tag) const override {
      ++_seals;
      _inner.seal_into(key, nonce, in, out, aad, tag);
    }
    bool open_into(std::span<const uint8_t> key, std::span<const uint8_t> nonce, std::span<const uint8_t> tag, std::span<const uint8_t> in,
                   std::span<uint8_t> out, std::span<const uint8_t> aad) const noexcept override {
      ++_opens;
      return _inner.open_into(key, nonce, tag, in, out, aad);
    }

   private:
    const dannan::crypto::Aead& _inner;
    std::atomic<size_t>& _seals;
    std::atomic<size_t>& _opens;
  };
  class Derives final : public dannan::crypto::Kdf {
   public:
    Derives(const dannan::crypto::Kdf& inner, std::atomic<size_t>& derives) : _inner(inner), _derives(derives) {}
    dannan::crypto::AlgorithmId id() const noexcept override { return _inner.id(); }
    dannan::crypto::Secret derive(std::span<const uint8_t> ikm, std::span<const uint8_t> salt, std::span<const uint8_t> info, size_t length) const override {
      ++_derives;
      return _inner.derive(ikm, salt, info, length);
    }

   private:
    const dannan::crypto::Kdf& _inner;
    std::atomic<size_t>& _derives;
  };

  Frames _frames;
  Derives _kdf;

 public:
  // The inner suite with the two counted.
  const dannan::crypto::Suite suite;
};

// The contract (v2, Sealing): the AEAD and the KDF are the Suite's, and the store makes no direct
// library call.
TEST(AgreeDurableStore, SealsAndDerivesThroughTheSuiteItIsGiven) {
  Rig rig;
  CountingSuite counting(rig.crypto.dannan());
  rig.suite = &counting.suite;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, Bytes(1000, 7))}})).kept);
  rig.open();
  EXPECT_EQ(rig.state("a").value, Bytes(1000, 7));
  EXPECT_GT(counting.seals.load(), 0u) << "sealed by another library";
  EXPECT_GT(counting.opens.load(), 0u) << "opened by another library";
  EXPECT_GT(counting.derives.load(), 0u) << "no file's key was derived";
}

// The contract (v2, Sealing): the store never seals under the node-local key directly; each file
// has a salt of its own and a key derived from it.
TEST(AgreeDurableStore, NoFrameOpensUnderTheNodeLocalKeyItself) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, Bytes(100, 7))}})).kept);
  rig.store.reset();
  rig.run();
  const auto segments = rig.segments();
  ASSERT_FALSE(segments.empty());
  for (const auto& path : segments) {
    auto file = rig.disk.open(path, dannan::storage::OpenMode::reading()).or_throw();
    Bytes bytes(static_cast<size_t>(file->size().or_throw()));
    ASSERT_EQ(file->read_at(0, bytes).or_throw(), bytes.size());
    dannan::net::Writer aad;
    const std::string label = "dagda/agree/1";
    aad.raw(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(label.data()), label.size()));
    aad.fixed(domain::domain_v1.bytes);
    aad.fixed(heads::space_id(domain::domain_v1, "space").bytes);
    aad.u64(1);
    // Wherever the first frame begins.
    for (size_t at = 0; at < 64 && at + 4 < bytes.size(); ++at) {
      const uint64_t length = dannan::net::Reader(std::span<const uint8_t>(bytes).subspan(at, 4)).u32();
      if (length > bytes.size() - at - 4) continue;
      EXPECT_FALSE(heads::open_frame(*test::key_of(9), aad.data(), std::span<const uint8_t>(bytes).subspan(at + 4, static_cast<size_t>(length))))
          << path.string() << " opens under the node-local key at " << at;
    }
  }
}

// ---- Founding a durable space (TODO/2026-12-25-founding-a-durable-space.md, section 7): what one
// store proves to the act, and what the act may make it do.

DurableStore::Token act_of(uint8_t fill) {
  DurableStore::Token out;
  out.fill(fill);
  return out;
}
using Acts = std::vector<DurableStore::Token>;

TEST(AgreeDurableStoreFounding, ABoundStoreVotesOnlyOnceItIsOpenedForThatAct) {
  for (const bool fresh : {false, true}) {
    SCOPED_TRACE(fresh ? "fresh" : "not fresh");
    Rig rig;
    rig.options.fresh = fresh;
    rig.open();
    const auto before = rig.founding();
    EXPECT_NE(before.opening, DurableStore::Token{});
    EXPECT_FALSE(before.kept);
    EXPECT_FALSE(before.failed);
    EXPECT_FALSE(before.done);
    EXPECT_TRUE(before.bound.empty());
    EXPECT_FALSE(before.opened);

    const auto bound = rig.bind(act_of(1), before.opening);
    EXPECT_TRUE(bound.done);
    EXPECT_EQ(bound.opening, before.opening);
    EXPECT_EQ(bound.bound, Acts{act_of(1)});
    EXPECT_FALSE(rig.store->ready()) << "votes while it is bound";

    rig.crash_and_open(false);
    EXPECT_FALSE(rig.store->ready()) << "a restart forgot the binding";
    const auto again = rig.founding();
    EXPECT_NE(again.opening, before.opening);
    EXPECT_EQ(again.bound, Acts{act_of(1)});
    EXPECT_FALSE(again.kept);

    EXPECT_FALSE(rig.open_for(act_of(2)).done) << "opened for an act it was never bound to";
    EXPECT_FALSE(rig.store->ready());

    const auto opened = rig.open_for(act_of(1));
    EXPECT_TRUE(opened.done);
    EXPECT_EQ(opened.opened, act_of(1));
    EXPECT_TRUE(rig.store->ready());

    rig.options.fresh = false;
    rig.crash_and_open(false);
    EXPECT_TRUE(rig.store->ready()) << "a restart forgot that it was opened";
    ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
    const auto repeated = rig.open_for(act_of(1));
    EXPECT_TRUE(repeated.done) << "the same act again is done already";
    EXPECT_TRUE(repeated.kept);
    EXPECT_FALSE(rig.bind(act_of(3), repeated.opening).done) << "an opened store is bound to no other act";
    EXPECT_TRUE(rig.store->ready());
    EXPECT_EQ(rig.state("a").value, Bytes{1});
  }
}

TEST(AgreeDurableStoreFounding, AStoreThatKeptAnythingIsNeitherBoundNorOpened) {
  AcceptorState promise;
  promise.promised = ballot(2);
  for (const auto& [what, state] : {std::pair<const char*, AcceptorState>{"a value", whole(2, {1})}, {"only a promise", promise}}) {
    for (const bool fresh : {false, true}) {
      SCOPED_TRACE(std::string(what) + (fresh ? ", voting" : ", recovering"));
      Rig rig;
      rig.options.fresh = fresh;
      rig.open();
      ASSERT_TRUE(rig.keep(0, held_of(0, {{"a", state}})).kept);
      for (const bool restarted : {false, true}) {
        if (restarted) rig.crash_and_open(false);
        const auto found = rig.founding();
        EXPECT_TRUE(found.kept);
        const auto refused = rig.bind(act_of(1), found.opening);
        EXPECT_FALSE(refused.done);
        EXPECT_TRUE(refused.kept) << "refused without its reason";
        EXPECT_TRUE(refused.bound.empty());
        EXPECT_FALSE(rig.open_for(act_of(1)).done);
        EXPECT_EQ(rig.store->ready(), fresh) << "a refusal changed whether it votes";
      }
    }
  }
}

TEST(AgreeDurableStoreFounding, WhatIsKeptAfterTheBindingRefusesTheOpen) {
  Rig rig;
  rig.options.fresh = false;
  rig.open();
  ASSERT_TRUE(rig.bind(act_of(1), rig.founding().opening).done);
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"a", whole(2, {1})}})).kept);
  const auto refused = rig.open_for(act_of(1));
  EXPECT_FALSE(refused.done);
  EXPECT_TRUE(refused.kept);
  EXPECT_FALSE(refused.opened);
  EXPECT_FALSE(rig.store->ready());
  // The others brought it up to date instead.
  rig.store->caught_up();
  rig.run();
  rig.crash_and_open(false);
  EXPECT_TRUE(rig.store->ready());
}

// The directory was wiped, or put back from a copy, between the question and the bind.
TEST(AgreeDurableStoreFounding, ABindForAnotherOpeningIsRefused) {
  Rig rig;
  rig.options.fresh = false;
  rig.open();
  const auto earlier = rig.founding().opening;
  rig.open();
  EXPECT_FALSE(rig.bind(act_of(1), earlier).done);
  EXPECT_TRUE(rig.founding().bound.empty());
  EXPECT_FALSE(rig.open_for(act_of(1)).done);
  EXPECT_TRUE(rig.bind(act_of(1), rig.founding().opening).done);
}

TEST(AgreeDurableStoreFounding, HoldsTheNewestEightActsAndOneBoundTwiceOnce) {
  Rig rig;
  rig.options.fresh = false;
  rig.open();
  const auto opening = rig.founding().opening;
  Acts expected;
  for (uint8_t i = 1; i <= 10; ++i) {
    ASSERT_TRUE(rig.bind(act_of(i), opening).done);
    ASSERT_TRUE(rig.bind(act_of(i), opening).done);
    if (i > 2) expected.push_back(act_of(i));
  }
  EXPECT_EQ(rig.founding().bound, expected);
  rig.crash_and_open(false);
  EXPECT_EQ(rig.founding().bound, expected);
  EXPECT_FALSE(rig.open_for(act_of(2)).done);
  EXPECT_TRUE(rig.open_for(act_of(3)).done) << "two acts at once: either may finish";
}

// The binding is all that is left: the store may have voted, whatever the host says.
TEST(AgreeDurableStoreFounding, ABindingWithoutItsLogIsLostState) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.bind(act_of(1), rig.founding().opening).done);
  ASSERT_TRUE(rig.open_for(act_of(1)).done);
  rig.store.reset();
  rig.run();
  for (const auto& path : rig.segments()) rig.disk.remove(path).or_throw();
  rig.disk.remove(root / "state").or_throw();
  ASSERT_TRUE(rig.options.fresh);
  for (const bool restarted : {false, true}) {
    SCOPED_TRACE(restarted ? "restarted" : "first");
    rig.open();
    EXPECT_FALSE(rig.store->ready());
    const auto found = rig.founding();
    EXPECT_TRUE(found.kept);
    EXPECT_FALSE(rig.bind(act_of(2), found.opening).done);
    EXPECT_FALSE(rig.open_for(act_of(1)).done);
    EXPECT_FALSE(rig.store->ready());
  }
  rig.store->caught_up();
  ASSERT_TRUE(rig.keep(0, held_of(1, {{"b", whole(3, {2})}})).kept);
  rig.open();
  EXPECT_TRUE(rig.store->ready());
  EXPECT_EQ(rig.state("b").value, Bytes{2});
}

// Its one segment may have held a keep.
TEST(AgreeDurableStoreFounding, ALostSegmentCountsAsKept) {
  Rig rig;
  rig.open();
  rig.store.reset();
  rig.run();
  rig.disk.remove(rig.segments().at(0)).or_throw();
  for (int i = 0; i < 2; ++i) {
    rig.open();
    const auto found = rig.founding();
    EXPECT_TRUE(found.kept);
    EXPECT_FALSE(rig.bind(act_of(1), found.opening).done);
    EXPECT_FALSE(rig.store->ready());
  }
}

// Power lost after every operation of the act. What was answered holds after the restart, no crash is
// taken for a vote, and the act always finishes.
TEST(AgreeDurableStoreFounding, HoldsAcrossACrashAtEveryOperationOfTheAct) {
  for (const bool fresh : {false, true}) {
    for (const bool tear : {false, true}) {
      for (uint64_t cut = 0;; ++cut) {
        SCOPED_TRACE("cut after " + std::to_string(cut) + (tear ? ", torn" : "") + (fresh ? ", fresh" : ""));
        Rig rig(cut + 1);
        rig.options.fresh = fresh;
        rig.disk.cut_after(cut);
        bool bound = false, opened = false;
        try {
          rig.open();
          bound = rig.bind(act_of(1), rig.founding().opening).done;
          if (bound) {
            EXPECT_FALSE(rig.store->ready());
            opened = rig.open_for(act_of(1)).done;
          }
        } catch (const dannan::storage::StorageError&) {
        }
        const bool finished = !rig.disk.is_cut();
        rig.options.fresh = false;
        rig.crash_and_open(tear);
        const auto found = rig.founding();
        ASSERT_FALSE(found.failed);
        ASSERT_FALSE(found.kept) << "a crash was taken for a vote";
        if (bound) {
          ASSERT_EQ(found.bound, Acts{act_of(1)}) << "said it was bound, and is not";
        }
        if (opened) {
          ASSERT_TRUE(rig.store->ready());
          ASSERT_EQ(found.opened, act_of(1));
        }
        if (!found.opened) {
          ASSERT_TRUE(rig.bind(act_of(1), found.opening).done);
          ASSERT_FALSE(rig.store->ready());
        }
        ASSERT_TRUE(rig.open_for(act_of(1)).done);
        rig.crash_and_open(tear);
        ASSERT_TRUE(rig.store->ready());
        if (finished) {
          ASSERT_TRUE(opened);
          break;
        }
      }
    }
  }
}

// The same, with the act stopped once it had bound: only the binding's own operations are cut.
TEST(AgreeDurableStoreFounding, ABindingAnsweredOutlivesACrashAtEveryOperation) {
  for (const bool tear : {false, true}) {
    for (uint64_t cut = 0;; ++cut) {
      SCOPED_TRACE("cut after " + std::to_string(cut) + (tear ? ", torn" : ""));
      Rig rig(cut + 1);
      rig.open();
      ASSERT_TRUE(rig.store->ready());
      const auto opening = rig.founding().opening;
      rig.disk.cut_after(cut);
      const bool bound = rig.bind(act_of(1), opening).done;
      const bool finished = !rig.disk.is_cut();
      rig.crash_and_open(tear);
      if (bound) {
        ASSERT_FALSE(rig.store->ready()) << "votes, though it answered that it would not";
        ASSERT_EQ(rig.founding().bound, Acts{act_of(1)});
      }
      if (finished) {
        ASSERT_TRUE(bound);
        break;
      }
    }
  }
}

TEST(AgreeDurableStoreFounding, AFullDiskRefusesTheBindingAndTheStoreGoesOn) {
  constexpr uint64_t capacity = 1 << 20;
  uint64_t refused = 0;
  for (uint64_t room = 0;; room += 50) {
    SCOPED_TRACE(std::to_string(room) + " bytes free");
    Rig rig(7, capacity);
    rig.open();
    const auto opening = rig.founding().opening;
    rig.fill_to(capacity, room);
    const auto got = rig.bind(act_of(1), opening);
    EXPECT_FALSE(got.failed);
    EXPECT_EQ(rig.store->ready(), !got.done) << "a binding refused stops nothing, and one made stops the votes";
    EXPECT_EQ(got.bound, got.done ? Acts{act_of(1)} : Acts{});
    rig.open();
    EXPECT_EQ(rig.store->ready(), !got.done);
    if (got.done) break;
    ++refused;
    rig.disk.remove("/somebody-else").or_throw();
    ASSERT_TRUE(rig.bind(act_of(1), rig.founding().opening).done);
    ASSERT_TRUE(rig.open_for(act_of(1)).done);
  }
  EXPECT_GT(refused, 1u);
}

TEST(AgreeDurableStoreFounding, AFullDiskRefusesTheOpenAndItIsFinishedLater) {
  constexpr uint64_t capacity = 1 << 20;
  uint64_t refused = 0;
  for (uint64_t room = 0;; room += 50) {
    SCOPED_TRACE(std::to_string(room) + " bytes free");
    Rig rig(7, capacity);
    rig.open();
    ASSERT_TRUE(rig.bind(act_of(1), rig.founding().opening).done);
    rig.fill_to(capacity, room);
    const auto got = rig.open_for(act_of(1));
    EXPECT_FALSE(got.failed);
    EXPECT_EQ(rig.store->ready(), got.done);
    rig.open();
    EXPECT_EQ(rig.store->ready(), got.done) << "a restart disagrees with the answer";
    if (got.done) break;
    ++refused;
    rig.disk.remove("/somebody-else").or_throw();
    ASSERT_TRUE(rig.open_for(act_of(1)).done);
    EXPECT_TRUE(rig.store->ready());
  }
  EXPECT_GT(refused, 1u);
}

TEST(AgreeDurableStoreFounding, AFailedSyncStopsItAndIsReported) {
  Rig rig;
  ForgetfulCache cache(rig.disk);
  rig.files = &cache;
  rig.open();
  const auto opening = rig.founding().opening;
  cache.fail_next_sync();
  const auto got = rig.bind(act_of(1), opening);
  EXPECT_FALSE(got.done);
  EXPECT_TRUE(got.failed);
  EXPECT_FALSE(rig.store->ready());
  EXPECT_FALSE(rig.bind(act_of(1), opening).done) << "a store that stopped is not bound";
}

// Caught up and bound at once: the later of the two holds, now and after a restart alike.
TEST(AgreeDurableStoreFounding, CaughtUpAndBoundTogetherAgreeWithTheNextStart) {
  for (const bool bind_first : {false, true}) {
    SCOPED_TRACE(bind_first ? "bound, then caught up" : "caught up, then bound");
    Rig rig;
    rig.options.fresh = false;
    rig.open();
    const auto opening = rig.founding().opening;
    std::optional<DurableStore::Founding> got;
    const auto bind = [&] { rig.store->bind(act_of(1), opening, [&](DurableStore::Founding answer) { got = std::move(answer); }); };
    if (bind_first) bind();
    rig.store->caught_up();
    if (!bind_first) bind();
    rig.run();
    ASSERT_TRUE(got && got->done);
    EXPECT_EQ(rig.store->ready(), bind_first);
    rig.crash_and_open(false);
    EXPECT_EQ(rig.store->ready(), bind_first);
  }
}

// The file by hand: its associated data is the marker's and the word "founding".
void rewrite_founding(Rig& rig, const Bytes& plain) {
  auto aad = segment_aad(0);
  for (const char c : std::string("founding")) aad.push_back(static_cast<uint8_t>(c));
  auto file = rig.disk.open(root / "founding", dannan::storage::OpenMode::writing()).or_throw();
  const auto frame = sealed_frame(*rig.suite, file_key(*rig.suite, *file, aad), aad, plain);
  file->truncate(16).or_throw();
  file->write_at(16, frame).or_throw();
  file->sync().or_throw();
}

TEST(AgreeDurableStoreFounding, ABindingFromANewerVersionRefusesTheOpen) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.bind(act_of(1), rig.founding().opening).done);
  rig.store.reset();
  rig.run();
  rewrite_founding(rig, {99, 1, 2, 3});
  EXPECT_THROW(rig.open(), std::runtime_error);
}

TEST(AgreeDurableStoreFounding, ADamagedBindingIsNoBindingAndSaysSo) {
  Rig rig;
  rig.open();
  ASSERT_TRUE(rig.bind(act_of(1), rig.founding().opening).done);
  rig.store.reset();
  rig.run();
  rig.damage(root / "founding", 30);
  rig.open();
  EXPECT_FALSE(rig.store->ready());
  const auto found = rig.founding();
  EXPECT_TRUE(found.bound.empty());
  EXPECT_FALSE(rig.open_for(act_of(1)).done);
  EXPECT_TRUE(test::saw(*rig.sink, dannan::status::LogLevel::warn, "founding"));
  EXPECT_TRUE(rig.bind(act_of(1), found.opening).done) << "bound again";
}

}  // namespace
}  // namespace dagda::agree
