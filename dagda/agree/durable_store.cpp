//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/agree/durable_store.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <deque>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "dagda/heads/sealed_file.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/identity/crypto.h"
#include "dannan/net/codec.h"

namespace dagda::agree {
namespace {

using dannan::agree::AcceptorState;
using dannan::agree::Ballot;
using dannan::agree::Bytes;
using dannan::agree::Held;
using dannan::agree::Name;
using dannan::agree::ReplicaSet;
using dannan::agree::Slot;
using dannan::agree::SlotState;
using dannan::contract::Lock;
using dannan::crypto::Secret;
using dannan::net::Reader;
using dannan::net::Writer;
using dannan::storage::ErrorClass;
using dannan::storage::File;
using dannan::storage::OpenMode;
using dannan::storage::Path;
using dannan::storage::StorageError;
using Kept = dannan::agree::AcceptorStore::Kept;

// 2: every slot record also holds Dannan 0.16.0's stamp floor and forget floor, kept as zero here.
constexpr uint8_t format_version = 2;
// The oldest this version reads: 1, whose records hold no floors.
constexpr uint8_t oldest_format = 1;
constexpr uint8_t kind_keep = 1;
constexpr uint8_t kind_chunk = 2;
// Version, kind, sequence, last synced.
constexpr size_t header_bytes = 1 + 1 + 8 + 8;
// A frame's length word; the nonce and the tag that follow it are the suite's.
constexpr uint64_t length_bytes = 4;
// What every file begins with, so that each has a key of its own.
constexpr uint64_t salt_bytes = 16;
// What a frame may carry beyond a chunk: a keep's names and ballots.
constexpr uint64_t frame_slack = 1024 * 1024;
constexpr std::string_view label = "dagda/agree/1";
constexpr std::string_view segment_suffix = ".seg";
// The two copies of the note lie this far apart, so that one bad sector takes one of them.
constexpr uint64_t note_spacing = 4096;
// The acts of founding a store stays bound to; the oldest goes first.
constexpr size_t most_bound = 8;

constexpr uint8_t flag_held = 1;
constexpr uint8_t flag_has_value = 2;
constexpr uint8_t flag_pieces = 4;

// A value's bytes that its files no longer give back.
class Unreadable : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};
// This keep cannot be taken, and nothing is wrong with the store.
class RefusedKeep : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Where some of a value's bytes lie: inside the plaintext of a frame of a segment. Segment 0,
// while a keep is being written, is the keep's own frame.
struct Piece {
  uint64_t segment = 0;
  uint64_t offset = 0;
  uint32_t frame_bytes = 0;
  uint32_t at = 0;
  uint32_t length = 0;
  bool operator==(const Piece&) const = default;
};

// A value as it lies on disk: the base's pieces in order, then each delta, one piece each.
struct Ref {
  std::vector<Piece> base;
  std::vector<Piece> deltas;
  uint64_t delta_bytes = 0;
  uint64_t length = 0;
  // The value itself, when it is small.
  std::optional<Bytes> small;
};

// One name: its state without the value, where the value lies, and the segment the state is in.
struct Entry {
  AcceptorState state;
  std::optional<Ref> ref;
  uint64_t segment = 0;

  bool touches(uint64_t index) const {
    const auto in = [&](const Piece& piece) { return piece.segment == index; };
    return segment == index || (ref && (std::any_of(ref->base.begin(), ref->base.end(), in) || std::any_of(ref->deltas.begin(), ref->deltas.end(), in)));
  }
};

struct SlotHeld {
  SlotState record;
  uint64_t segment = 0;
  // Keyed by the name's bytes; std::string compares them unsigned.
  std::map<std::string, Entry> names;
};

struct Marker {
  bool whole = false;
  uint64_t oldest = 1;
  uint64_t first = 1;
  uint64_t head = 1;
  uint64_t synced = 0;
  Ballot floor;
};

// One name of a keep, ready to write. `fresh` is the bytes it adds: a whole value, or a delta.
struct Change {
  enum class Adds : uint8_t { nothing, value, delta };
  std::string key;
  bool erase = false;
  Entry entry;
  Adds adds = Adds::nothing;
  Bytes fresh;
};

std::string key_of(std::span<const uint8_t> name) { return {reinterpret_cast<const char*>(name.data()), name.size()}; }
Name name_of(const std::string& key) { return Name(key.begin(), key.end()); }
std::span<const uint8_t> bytes_of(std::string_view text) { return {reinterpret_cast<const uint8_t*>(text.data()), text.size()}; }

// About what an entry takes written whole.
uint64_t cost_of(const std::string& key, const Entry& entry) {
  return 160 + key.size() + entry.state.summary.size() + 40 * entry.state.ancestry.size() + (entry.ref ? entry.ref->length + 60 : 0);
}
uint64_t cost_of(const SlotState& record) {
  const auto nodes = [](const std::optional<ReplicaSet>& set) { return set ? set->nodes.size() : 0; };
  return 160 + 16 * (nodes(record.served) + nodes(record.pending_from));
}

void write(Writer& out, const Ballot& ballot) {
  out.u64(ballot.counter);
  out.fixed(ballot.node.bytes);
  out.fixed(ballot.epoch.bytes);
}
Ballot read_ballot(Reader& in) {
  Ballot out;
  out.counter = in.u64();
  out.node.bytes = in.fixed<16>();
  out.epoch.bytes = in.fixed<16>();
  return out;
}

void write(Writer& out, const std::optional<ReplicaSet>& set) {
  out.u8(set ? 1 : 0);
  if (!set) return;
  out.u64(set->version);
  out.u32(static_cast<uint32_t>(set->nodes.size()));
  for (const auto& node : set->nodes) out.fixed(node.bytes);
}
std::optional<ReplicaSet> read_set(Reader& in) {
  if (in.u8() == 0) return std::nullopt;
  ReplicaSet out;
  out.version = in.u64();
  const auto count = in.u32();
  for (uint32_t i = 0; i < count; ++i) out.nodes.emplace_back().bytes = in.fixed<16>();
  return out;
}

// The record's floors (format 2) follow its promise. This version keeps neither: it writes both as zero
// and refuses either when it is not, since a store that kept them is stepped back from only by losing
// a floor, and a lost floor is lost state. Dagda on Dannan 0.16.0 keeps them in these bytes.
void write(Writer& out, const SlotState& record) {
  write(out, record.served);
  write(out, record.pending_from);
  write(out, record.promised);
  out.u64(0);
  write(out, Ballot{});
}
SlotState read_record(Reader& in, uint8_t version) {
  SlotState out;
  out.served = read_set(in);
  out.pending_from = read_set(in);
  out.promised = read_ballot(in);
  if (version < 2) return out;
  if (const auto stamp_floor = in.u64(); stamp_floor != 0)
    throw dannan::net::DecodeError("a slot record holds a stamp floor of " + std::to_string(stamp_floor) +
                                   ", kept by a Dagda on Dannan 0.16.0 or later, which this version would drop");
  if (read_ballot(in) != Ballot{})
    throw dannan::net::DecodeError("a slot record holds a forget floor, kept by a Dagda on Dannan 0.16.0 or later, which this version would drop");
  return out;
}

std::string segment_name(uint64_t index) {
  constexpr std::string_view digits = "0123456789abcdef";
  std::string out(16, '0');
  for (size_t i = 16; i-- > 0; index >>= 4U) out[i] = digits[index & 15U];
  return out + std::string(segment_suffix);
}
std::optional<uint64_t> segment_index(std::string_view name) {
  if (name.size() != 16 + segment_suffix.size() || !name.ends_with(segment_suffix)) return std::nullopt;
  uint64_t out = 0;
  for (const char c : name.substr(0, 16)) {
    const bool digit = c >= '0' && c <= '9';
    if (!digit && (c < 'a' || c > 'f')) return std::nullopt;
    out = (out << 4U) | static_cast<uint64_t>(digit ? c - '0' : c - 'a' + 10);
  }
  return out;
}

// A file read forwards, a window at a time. What at() gives holds until it is called again.
// `slack` more is read each time, for a reader that asks for up to that much at every offset.
class Window {
 public:
  Window(File& file, uint64_t size, uint64_t slack = 0) : _file(file), _size(size), _slack(slack) {}
  std::span<const uint8_t> at(uint64_t offset, size_t count) {
    if (offset < _start || offset + count > _start + _buffer.size()) {
      _start = offset;
      _buffer.resize(static_cast<size_t>(std::min<uint64_t>(std::max<uint64_t>(count, window) + _slack, _size - offset)));
      if (_file.read_at(offset, _buffer).or_throw() != _buffer.size()) throw std::runtime_error("a segment file ended before its size");
    }
    return std::span<const uint8_t>(_buffer).subspan(static_cast<size_t>(offset - _start), count);
  }

 private:
  static constexpr uint64_t window = 1024 * 1024;
  File& _file;
  uint64_t _size;
  uint64_t _slack;
  uint64_t _start = 0;
  Bytes _buffer;
};

}  // namespace

// Everything the store is, held by its queued work as well as by the store. Members not guarded
// are the strand's, and the constructor's before anything is posted.
class DurableStore::Core : public std::enable_shared_from_this<DurableStore::Core> {
 public:
  Core(Parts parts, Codec codec, DurableStoreOptions options)
      : _files(parts.files),
        _directory(std::move(parts.directory)),
        _key(std::move(parts.key)),
        _strand(boost::asio::make_strand(std::move(parts.disk))),
        _completions(std::move(parts.completions)),
        _logger(std::move(parts.logger)),
        _codec(std::move(codec)),
        _options(options),
        _suite(parts.suite),
        _envelope(_suite.frames.nonce_size() + _suite.frames.tag_size()),
        _max_frame(length_bytes + _envelope + header_bytes + _options.chunk_bytes + frame_slack),
        _max_queued(_options.max_queued_bytes != 0 ? _options.max_queued_bytes : 2 * static_cast<uint64_t>(_options.max_value_bytes)),
        _space(parts.space) {
    if (!_key) throw std::invalid_argument("a durable acceptor store needs the node-local key");
    if (_options.chunk_bytes == 0 || _options.chunk_bytes > 64 * 1024 * 1024) throw std::invalid_argument("chunk_bytes is from 1 to 64 MiB");
    if (_options.segment_bytes == 0) throw std::invalid_argument("segment_bytes is at least 1");
    Writer aad;
    aad.raw(bytes_of(label));
    aad.fixed(parts.domain.bytes);
    aad.fixed(heads::space_id(parts.domain, parts.space).bytes);
    _aad = aad.take();
    open();
  }

  void load(Slot slot, std::vector<Name> names, bool every, bool values, std::function<void(Held)> done) {
    bool from_disk = false;
    auto held = gather(slot, names, every, values, from_disk);
    if (!from_disk) return answer(std::move(done), std::move(held));
    boost::asio::post(_strand, [self = shared_from_this(), slot, names = std::move(names), every, done = std::move(done)]() mutable {
      std::vector<std::pair<size_t, Ref>> reads;
      bool unused = false;
      auto out = self->gather(slot, names, every, true, unused, &reads);
      for (const auto& [i, ref] : reads) out.states[i].value = self->read_or_fail(ref);
      self->answer(std::move(done), std::move(out));
    });
  }

  void keep(Slot slot, const Held& held, std::function<void(Kept)> done) {
    uint64_t bytes = 0;
    for (const auto& state : held.states) bytes += (state.value ? state.value->size() : 0) + (state.delta ? state.delta->size() : 0);
    bool start = false;
    {
      Lock lock(_mutex);
      // Past the queue's bound, refused and asked again; one keep alone always waits.
      const bool refused = !_queue.empty() && _queued_bytes + bytes > _max_queued;
      if (refused) {
        lock.unlock();
        return answer(std::move(done), Kept{});
      }
      _queue.push_back({slot, held, std::move(done), bytes});
      _queued_bytes += bytes;
      start = !std::exchange(_running, true);
    }
    if (start) post_run();
  }

  bool ready() const { return _ready.load() && !_failed.load(); }

  void records(std::function<void(std::vector<std::pair<Slot, SlotState>>)> done) {
    std::vector<std::pair<Slot, SlotState>> out;
    {
      Lock lock(_mutex);
      for (const auto& [slot, held] : _slots) out.emplace_back(slot, held.record);
    }
    answer(std::move(done), std::move(out));
  }

  void caught_up() {
    if (_failed.load()) return;
    _ready.store(true);
    boost::asio::post(_strand, [self = shared_from_this()] {
      if (self->_failed.load()) return;
      // Again, on the strand: a binding between the call and here had stopped it.
      self->_ready.store(true);
      if (self->_marker.whole) return;
      auto marker = self->_marker;
      marker.whole = true;
      try {
        self->write_marker(marker);
      } catch (const StorageError& error) {
        if (error.error().kind != ErrorClass::no_room) return self->fail(error.what());
        self->_logger.warn("the disk is full: after a restart this store will need to catch up again");
      }
    });
  }

  void page(Slot slot, const std::optional<Name>& after, PageBounds bounds, std::function<void(std::optional<Page>)> done) {
    bool from_disk = false;
    auto found = gather_page(slot, after, bounds, from_disk);
    if (!from_disk) return answer(std::move(done), std::optional<Page>(std::move(found)));
    boost::asio::post(_strand, [self = shared_from_this(), slot, after, bounds, done = std::move(done)]() mutable {
      std::vector<std::pair<size_t, Ref>> reads;
      bool unused = false;
      std::optional<Page> out = self->gather_page(slot, after, bounds, unused, &reads);
      for (const auto& [i, ref] : reads) {
        auto value = self->read_or_fail(ref);
        if (!value) {
          out.reset();
          break;
        }
        out->names[i].second.value = std::move(value);
      }
      self->answer(std::move(done), std::move(out));
    });
  }

  Figures figures() const {
    Lock lock(_mutex);
    auto out = _figures;
    out.live_bytes = _live;
    out.failed = _failed.load();
    out.seals = _seals.load(std::memory_order_relaxed);
    return out;
  }

  void founding(std::function<void(Founding)> done) {
    boost::asio::post(_strand, [self = shared_from_this(), done = std::move(done)]() mutable { self->answer(std::move(done), self->proof(false)); });
  }
  void bind(const Token& act, const Token& opening, std::function<void(Founding)> done) {
    boost::asio::post(_strand, [self = shared_from_this(), act, opening, done = std::move(done)]() mutable {
      const bool bound = self->bind_now(act, opening);
      self->answer(std::move(done), self->proof(bound));
    });
  }
  void open_for(const Token& act, std::function<void(Founding)> done) {
    boost::asio::post(_strand, [self = shared_from_this(), act, done = std::move(done)]() mutable {
      const bool opened = self->open_now(act);
      self->answer(std::move(done), self->proof(opened));
    });
  }

 private:
  struct Segment {
    std::unique_ptr<File> file;
    // What its frames seal under; none when the file has lost its salt, and then nothing in it opens.
    Secret key;
    uint64_t bytes = 0;
    // The sequence its first frame has, or would have.
    uint64_t first = 0;
  };
  struct Pending {
    Slot slot;
    Held held;
    std::function<void(Kept)> done;
    uint64_t bytes = 0;
  };
  // What a batch has written and not yet synced: what later keeps in it see, and what the index
  // becomes once it is. A name erased is there with nothing.
  struct Stage {
    struct At {
      SlotState record;
      std::map<std::string, std::optional<Entry>> names;
    };
    std::map<Slot, At> slots;
    Ballot floor;
    uint64_t segment = 0;
  };
  // One thing compaction may have to copy: a name, or a slot's record.
  struct Work {
    Slot slot;
    std::optional<std::string> key;
  };
  // What one pass over the segments found.
  struct Replay {
    uint64_t expected = 0;
    uint64_t vouched = 0;
    uint64_t highest = 0;
    uint64_t opened = 0;
    bool gap = false;
    bool lost = false;
    // Where the frames that follow on without a gap end in the newest segment.
    uint64_t head_end = 0;
    // Each segment's frames read, in order: where each begins, and how long it is.
    std::map<uint64_t, std::vector<std::pair<uint64_t, uint64_t>>> frames;
  };

  template <class Done, class Value>
  void answer(Done done, Value value) {
    boost::asio::post(_completions, [done = std::move(done), value = std::move(value)]() mutable { done(std::move(value)); });
  }

  Bytes aad_of(uint64_t segment) const {
    Writer out;
    out.raw(_aad);
    out.u64(segment);
    return out.take();
  }

  // ---- Sealing (build/durable-contract.md v2): every file begins with a salt of its own, and its
  // frames seal under the key the suite's KDF draws from the node-local key, that salt, and what
  // the file is. A value never passes through a Secret's locked pages: only keys do.

  Secret key_for(std::span<const uint8_t> salt, std::span<const uint8_t> info) const {
    return _suite.kdf.derive(_key->bytes(), salt, info, _suite.frames.key_size());
  }
  Bytes fresh_salt() const {
    Bytes out(salt_bytes);
    _suite.entropy.fill(out);
    return out;
  }
  // A frame: its length, then the nonce, the ciphertext and the tag.
  Bytes seal(const Secret& key, std::span<const uint8_t> aad, std::span<const uint8_t> plain) const {
    const auto nonce_size = _suite.frames.nonce_size();
    const uint64_t length = _envelope + plain.size();
    if (length > std::numeric_limits<uint32_t>::max()) throw std::runtime_error("a frame too long to seal");
    _seals.fetch_add(1, std::memory_order_relaxed);
    Writer word;
    word.u32(static_cast<uint32_t>(length));
    Bytes out(static_cast<size_t>(length_bytes + length));
    std::copy(word.data().begin(), word.data().end(), out.begin());
    const std::span<uint8_t> frame(out);
    const auto nonce = frame.subspan(length_bytes, nonce_size);
    _suite.entropy.fill(nonce);
    _suite.frames.seal_into(key.reveal(), nonce, plain, frame.subspan(length_bytes + nonce_size, plain.size()), aad,
                            frame.subspan(length_bytes + nonce_size + plain.size()));
    return out;
  }
  // What a frame's envelope, all of it after the length, holds; nothing if it does not open.
  std::optional<Bytes> open(const Secret& key, std::span<const uint8_t> aad, std::span<const uint8_t> envelope) const {
    if (key.size() == 0 || envelope.size() < _envelope) return std::nullopt;
    const auto nonce_size = _suite.frames.nonce_size();
    const auto length = envelope.size() - _envelope;
    Bytes out(length);
    if (!_suite.frames.open_into(key.reveal(), envelope.first(nonce_size), envelope.last(_suite.frames.tag_size()), envelope.subspan(nonce_size, length), out,
                                 aad))
      return std::nullopt;
    return out;
  }
  // A small file's contents, a salt then one frame; nothing if they do not open.
  std::optional<Bytes> open_file(std::span<const uint8_t> bytes, std::span<const uint8_t> info) const {
    if (bytes.size() <= salt_bytes + length_bytes) return std::nullopt;
    const uint64_t length = Reader(bytes.subspan(salt_bytes, length_bytes)).u32();
    if (length > bytes.size() - salt_bytes - length_bytes) return std::nullopt;
    return open(key_for(bytes.first(salt_bytes), info), info, bytes.subspan(salt_bytes + length_bytes, static_cast<size_t>(length)));
  }
  // A small file's contents: a fresh salt, then the one frame.
  Bytes seal_file(std::span<const uint8_t> info, std::span<const uint8_t> plain) const {
    auto out = fresh_salt();
    const auto sealed = seal(key_for(out, info), info, plain);
    out.insert(out.end(), sealed.begin(), sealed.end());
    return out;
  }

  void fail(const std::string& why) {
    _failed.store(true);
    _compacting = false;
    _passes = 0;
    _logger.error("the acceptor store " + _directory.string() + " stopped voting until it is opened again: " + why);
  }

  // ---- Reading what is held.

  Held gather(Slot slot, const std::vector<Name>& names, bool every, bool values, bool& from_disk, std::vector<std::pair<size_t, Ref>>* reads = nullptr) const {
    Lock lock(_mutex);
    Held out;
    out.floor = _floor;
    const auto found = _slots.find(slot);
    if (found != _slots.end()) out.slot = found->second.record;
    const auto add = [&](const Name& name, const Entry* entry) {
      out.names.push_back(name);
      auto& state = out.states.emplace_back();
      if (!entry) return;
      state = entry->state;
      if (values) give_value(*entry, state, out.states.size() - 1, from_disk, reads);
    };
    if (found == _slots.end()) {
      for (const auto& name : names) add(name, nullptr);
      return out;
    }
    const auto& held = found->second.names;
    for (const auto& name : names) {
      const auto at = held.find(key_of(name));
      add(name, at == held.end() ? nullptr : &at->second);
    }
    if (every) {
      std::vector<std::string> asked;
      for (const auto& name : names) asked.push_back(key_of(name));
      std::sort(asked.begin(), asked.end());
      for (const auto& [key, entry] : held)
        if (!std::binary_search(asked.begin(), asked.end(), key)) add(name_of(key), &entry);
    }
    return out;
  }

  Page gather_page(Slot slot, const std::optional<Name>& after, PageBounds bounds, bool& from_disk,
                   std::vector<std::pair<size_t, Ref>>* reads = nullptr) const {
    Lock lock(_mutex);
    Page out;
    const auto found = _slots.find(slot);
    if (found == _slots.end()) return out;
    const auto& names = found->second.names;
    uint64_t bytes = 0;
    for (auto it = after ? names.upper_bound(key_of(*after)) : names.begin(); it != names.end(); ++it) {
      const auto& entry = it->second;
      if (!entry.state.has_value) continue;
      const auto length = bounds.values && entry.ref ? entry.ref->length : 0;
      if (!out.names.empty() && (out.names.size() >= bounds.names || bytes + length > bounds.value_bytes)) {
        out.more = true;
        break;
      }
      bytes += length;
      auto& state = out.names.emplace_back(name_of(it->first), entry.state).second;
      if (bounds.values) give_value(entry, state, out.names.size() - 1, from_disk, reads);
    }
    return out;
  }

  static void give_value(const Entry& entry, AcceptorState& state, size_t index, bool& from_disk, std::vector<std::pair<size_t, Ref>>* reads) {
    if (!entry.ref) return;
    if (entry.ref->small) {
      state.value = entry.ref->small;
      return;
    }
    from_disk = true;
    if (reads) reads->emplace_back(index, *entry.ref);
  }

  std::optional<Bytes> read_or_fail(const Ref& ref) {
    try {
      return read_value(ref);
    } catch (const std::exception& error) {
      fail(error.what());
      return std::nullopt;
    }
  }

  void read_piece(const Piece& piece, Bytes& into) {
    const auto found = _segments.find(piece.segment);
    if (found == _segments.end()) throw Unreadable("a value lies in a segment that is gone: " + segment_name(piece.segment));
    auto& segment = found->second;
    // Written by this batch, and still in memory.
    if (piece.offset >= segment.bytes) flush();
    Bytes frame(piece.frame_bytes);
    const auto read = segment.file->read_at(piece.offset, frame).or_throw();
    std::optional<Bytes> plain;
    if (read == frame.size() && frame.size() > length_bytes)
      plain = open(segment.key, aad_of(piece.segment), std::span<const uint8_t>(frame).subspan(length_bytes));
    if (!plain || static_cast<uint64_t>(piece.at) + piece.length > plain->size())
      throw Unreadable("a value at offset " + std::to_string(piece.offset) + " of " + segment_name(piece.segment) + " does not open");
    const auto from = plain->begin() + static_cast<std::ptrdiff_t>(piece.at);
    into.insert(into.end(), from, from + static_cast<std::ptrdiff_t>(piece.length));
  }

  Bytes read_value(const Ref& ref) {
    if (ref.small) return *ref.small;
    Bytes out;
    out.reserve(static_cast<size_t>(ref.length));
    for (const auto& piece : ref.base) read_piece(piece, out);
    for (const auto& piece : ref.deltas) {
      Bytes delta;
      read_piece(piece, delta);
      auto applied = _codec.apply ? _codec.apply(out, delta) : std::nullopt;
      if (!applied) throw Unreadable("a delta that was applied once no longer applies");
      out = std::move(*applied);
    }
    if (out.size() != ref.length) throw Unreadable("a value came back " + std::to_string(out.size()) + " bytes long, not " + std::to_string(ref.length));
    return out;
  }

  // ---- Writing: a batch is begin(), frames, then end(), or abandon() on a full disk.

  Segment& head() { return _segments.rbegin()->second; }
  uint64_t head_index() const { return _segments.rbegin()->first; }

  void write_marker(const Marker& marker) {
    Writer out;
    out.u8(format_version);
    out.u8(marker.whole ? 1 : 0);
    out.u64(marker.oldest);
    out.u64(marker.first);
    out.u64(marker.head);
    out.u64(marker.synced);
    write(out, marker.floor);
    replace_file("state", seal_file(aad_of(0), out.data()));
    _marker = marker;
  }
  // The whole of a small file, or the one there before.
  void replace_file(const std::string& name, const Bytes& sealed) {
    const auto next = _directory / (name + ".next");
    {
      auto mode = OpenMode::creating();
      mode.truncate = true;
      auto file = _files.open(next, mode).or_throw();
      file->write_at(0, sealed).or_throw();
      file->sync().or_throw();
      file->close().or_throw();
    }
    _files.rename(next, _directory / name).or_throw();
    _files.sync_directory(_directory).or_throw();
  }

  // ---- The act that founds the space.

  // A store that lost its only segment goes on in the second, so the marker's part is needed too.
  bool kept_anything() const { return _next != 1 || _synced != 0 || _marker.head != 1 || _marker.first != 1; }

  Founding proof(bool done) const {
    Founding out;
    out.opening = _opening;
    out.kept = kept_anything();
    out.failed = _failed.load();
    out.bound = _bound;
    out.opened = _opened;
    out.done = done && !out.failed;
    return out;
  }

  bool is_bound(const Token& act) const { return std::find(_bound.begin(), _bound.end(), act) != _bound.end(); }

  // The marker stays the one word on voting after a restart: `founding` is written before it, so a
  // crash between the two leaves a store that never answered that it was bound, and may still vote.
  bool bind_now(const Token& act, const Token& opening) {
    if (_failed.load() || kept_anything() || _opened || opening != _opening) return false;
    if (is_bound(act) && !_marker.whole && !_ready.load()) return true;
    const auto before = _bound;
    const bool voted = _ready.load();
    return attempt(
        "bind it to an act of founding",
        [&] {
          if (!is_bound(act)) {
            if (_bound.size() == most_bound) _bound.erase(_bound.begin());
            _bound.push_back(act);
            write_founding();
          }
          _ready.store(false);
          auto marker = marker_now();
          marker.whole = false;
          write_marker(marker);
        },
        [&] {
          _bound = before;
          _ready.store(voted);
        });
  }

  // `opened` is written before the marker, so that what a crash or a full disk leaves between the two
  // is finished by the same act asking again.
  bool open_now(const Token& act) {
    if (_failed.load()) return false;
    if (_opened == act && _marker.whole) return true;
    if (kept_anything() || !is_bound(act) || (_opened && _opened != act)) return false;
    const auto before = _opened;
    return attempt(
        "open it for the act that founds its space",
        [&] {
          if (!_opened) {
            _opened = act;
            write_founding();
          }
          auto marker = marker_now();
          marker.whole = true;
          write_marker(marker);
          _ready.store(true);
        },
        [&] { _opened = before; });
  }

  // A full disk refuses the call and `undo` takes back what memory held of it; any other fault stops
  // the store.
  template <class Step, class Undo>
  bool attempt(std::string_view what, Step step, Undo undo) {
    try {
      step();
      return true;
    } catch (const StorageError& error) {
      if (error.error().kind != ErrorClass::no_room) {
        fail(error.what());
        return false;
      }
      undo();
      _logger.warn("the disk is full: the acceptor store " + _directory.string() + " could not " + std::string(what));
    } catch (const std::exception& error) {
      fail(error.what());
    }
    return false;
  }

  Bytes founding_aad() const {
    Writer out;
    out.raw(aad_of(0));
    out.raw(bytes_of("founding"));
    return out.take();
  }
  void write_founding() {
    Writer out;
    out.u8(format_version);
    out.u8(_opened ? 1 : 0);
    out.fixed(_opened.value_or(Token{}));
    out.u8(static_cast<uint8_t>(_bound.size()));
    for (const auto& act : _bound) out.fixed(act);
    replace_file("founding", seal_file(founding_aad(), out.data()));
  }

  Bytes note_aad() const {
    Writer out;
    out.raw(aad_of(0));
    out.raw(bytes_of("note"));
    return out.take();
  }
  // What is synced, beside the log: damage to its last frame is otherwise a write cut short. The
  // frame itself says it only of those before it. Never synced: one that is old, torn or not there
  // claims less, and nothing else.
  void write_note() {
    if (_synced <= _noted) return;
    Writer out;
    out.u8(format_version);
    out.u64(_synced);
    const auto sealed = seal_file(note_aad(), out.data());
    try {
      if (!_note) _note = _files.open(_directory / "note", OpenMode::creating()).or_throw();
      _note->write_at(_note_at, sealed).or_throw();
    } catch (const StorageError& error) {
      if (error.error().kind != ErrorClass::no_room) throw;
      return;
    }
    _noted = _synced;
    _note_at = note_spacing - _note_at;
  }
  // The newest whole copy; the next is written over the other.
  void read_note() {
    const auto path = _directory / "note";
    auto opened = _files.open(path, OpenMode::writing());
    if (!opened) {
      if (opened.error().kind == ErrorClass::absent) return;
      throw StorageError(opened.error());
    }
    _note = std::move(opened.value());
    const auto size = _note->size().or_throw();
    for (const uint64_t at : {uint64_t{0}, note_spacing}) {
      if (at >= size) continue;
      Bytes sealed(static_cast<size_t>(salt_bytes + length_bytes + _envelope + 64));
      sealed.resize(_note->read_at(at, sealed).or_throw());
      const auto plain = open_file(sealed, note_aad());
      if (!plain) continue;
      Reader in(*plain);
      require_version(in.u8(), path, at);
      const auto synced = in.u64();
      in.finish();
      if (synced <= _noted) continue;
      _noted = synced;
      _note_at = note_spacing - at;
    }
  }

  Segment make_segment(uint64_t index) {
    auto mode = OpenMode::creating();
    mode.truncate = true;
    Segment out;
    out.file = _files.open(_directory / segment_name(index), mode).or_throw();
    const auto salt = fresh_salt();
    out.file->write_at(0, salt).or_throw();
    out.file->sync().or_throw();
    out.key = key_for(salt, aad_of(index));
    out.bytes = salt_bytes;
    out.first = _next;
    _files.sync_directory(_directory).or_throw();
    return out;
  }

  // The current marker, with what moves on by itself.
  Marker marker_now() const {
    auto out = _marker;
    out.synced = _synced;
    Lock lock(_mutex);
    out.floor = _floor;
    return out;
  }

  // What abandon() goes back to: nothing before it is ever cut.
  void mark_batch() {
    _batch_bytes = head().bytes;
    _batch_next = _next;
  }
  void begin() {
    // Before anything that can fail for want of room, and again once the head has moved.
    mark_batch();
    if (head().bytes >= _options.segment_bytes) {
      const auto index = head_index() + 1;
      auto segment = make_segment(index);
      auto marker = marker_now();
      marker.head = index;
      write_marker(marker);
      _segments.emplace(index, std::move(segment));
      mark_batch();
    }
  }
  void end() {
    flush();
    head().file->sync().or_throw();
    _synced = _next - 1;
    mark_batch();
  }
  // Nothing of the batch was said to be kept, so its bytes go and its sequences are used again.
  void abandon() {
    _buffer.clear();
    head().file->truncate(_batch_bytes).or_throw();
    // So that no frame cut here can follow one written in its place.
    head().file->sync().or_throw();
    head().bytes = _batch_bytes;
    _next = _batch_next;
  }

  void flush() {
    if (_buffer.empty()) return;
    head().file->write_at(head().bytes, _buffer).or_throw();
    head().bytes += _buffer.size();
    _buffer.clear();
  }

  // Where the frame went; `at` and `length` are the caller's.
  Piece put_frame(uint8_t kind, std::span<const uint8_t> body) {
    Writer plain;
    plain.u8(format_version);
    plain.u8(kind);
    plain.u64(_next);
    plain.u64(_synced);
    plain.raw(body);
    const auto sealed = seal(head().key, aad_of(head_index()), plain.data());
    Piece out;
    out.segment = head_index();
    out.offset = head().bytes + _buffer.size();
    out.frame_bytes = static_cast<uint32_t>(sealed.size());
    ++_next;
    _buffer.insert(_buffer.end(), sealed.begin(), sealed.end());
    if (_buffer.size() >= _options.chunk_bytes) flush();
    return out;
  }

  // Writes a name into a keep's body; bytes that do not fit go in chunk frames before it.
  void encode(Writer& body, Change& change) {
    body.bytes(bytes_of(change.key));
    if (change.erase) return body.u8(0);
    auto& [state, ref, segment] = change.entry;
    body.u8(static_cast<uint8_t>(flag_held | (state.has_value ? flag_has_value : 0) | (ref ? flag_pieces : 0)));
    write(body, state.promised);
    write(body, state.accepted);
    write(body, state.changed_at);
    body.bytes(state.summary);
    body.u32(static_cast<uint32_t>(state.ancestry.size()));
    for (const auto& ballot : state.ancestry) write(body, ballot);
    if (!ref) return;
    const std::span<const uint8_t> fresh(change.fresh);
    if (change.adds != Change::Adds::nothing && !fresh.empty()) {
      auto& into = change.adds == Change::Adds::delta ? ref->deltas : ref->base;
      if (body.data().size() + fresh.size() <= _options.chunk_bytes) {
        into.push_back({.length = static_cast<uint32_t>(fresh.size())});
      } else {
        for (size_t at = 0; at < fresh.size(); at += _options.chunk_bytes) {
          const auto chunk = fresh.subspan(at, std::min(_options.chunk_bytes, fresh.size() - at));
          auto piece = put_frame(kind_chunk, chunk);
          piece.at = header_bytes;
          piece.length = static_cast<uint32_t>(chunk.size());
          into.push_back(piece);
        }
      }
    }
    body.u64(ref->length);
    body.u64(ref->delta_bytes);
    for (auto* pieces : {&ref->base, &ref->deltas}) {
      body.u32(static_cast<uint32_t>(pieces->size()));
      for (auto& piece : *pieces) {
        body.u8(piece.segment == 0 ? 1 : 0);
        if (piece.segment == 0) {
          body.u32(piece.length);
          piece.at = static_cast<uint32_t>(header_bytes + body.data().size());
          body.raw(fresh);
        } else {
          body.u64(piece.segment);
          body.u64(piece.offset);
          body.u32(piece.frame_bytes);
          body.u32(piece.at);
          body.u32(piece.length);
        }
      }
    }
  }

  void write_keep(Slot slot, const SlotState& record, std::vector<Change>& changes, Stage& stage) {
    // Where the keep begins, so that one refused at the bound takes its chunk frames back with it.
    const auto mark_bytes = head().bytes;
    const auto mark_buffer = _buffer.size();
    const auto mark_next = _next;
    Writer body;
    body.u32(slot);
    write(body, record);
    write(body, stage.floor);
    body.u32(static_cast<uint32_t>(changes.size()));
    for (auto& change : changes) encode(body, change);
    if (length_bytes + _envelope + header_bytes + body.data().size() > _max_frame) {
      if (head().bytes == mark_bytes) {
        _buffer.resize(mark_buffer);
      } else {
        head().file->truncate(mark_bytes + mark_buffer).or_throw();
        head().bytes = mark_bytes + mark_buffer;
        _buffer.clear();
      }
      _next = mark_next;
      throw RefusedKeep("its frame would be longer than " + std::to_string(_max_frame) + " bytes, the longest there is");
    }
    const auto frame = put_frame(kind_keep, body.data());
    auto& at = stage.slots[slot];
    at.record = record;
    stage.segment = frame.segment;
    for (auto& change : changes) {
      if (change.erase) {
        at.names[change.key].reset();
        continue;
      }
      change.entry.segment = frame.segment;
      if (change.entry.ref)
        for (auto* pieces : {&change.entry.ref->base, &change.entry.ref->deltas})
          for (auto& piece : *pieces)
            if (piece.segment == 0) {
              piece.segment = frame.segment;
              piece.offset = frame.offset;
              piece.frame_bytes = frame.frame_bytes;
            }
      at.names[change.key] = std::move(change.entry);
    }
  }

  void set_entry(SlotHeld& held, const std::string& key, std::optional<Entry> entry) DANNAN_REQUIRES(_mutex) {
    const auto found = held.names.find(key);
    if (found != held.names.end()) {
      _live -= cost_of(key, found->second);
      --_figures.names;
      if (!entry) held.names.erase(found);
    }
    if (!entry) return;
    _live += cost_of(key, *entry);
    ++_figures.names;
    held.names.insert_or_assign(key, std::move(*entry));
  }
  void set_record(Slot slot, const SlotState& record, uint64_t segment) DANNAN_REQUIRES(_mutex) {
    const auto [at, made] = _slots.try_emplace(slot);
    if (!made) _live -= cost_of(at->second.record);
    _live += cost_of(record);
    at->second.record = record;
    at->second.segment = segment;
  }
  void commit(Stage& stage, uint64_t keeps) {
    Lock lock(_mutex);
    _floor = std::max(_floor, stage.floor);
    for (auto& [slot, at] : stage.slots) {
      set_record(slot, at.record, stage.segment);
      auto& held = _slots.at(slot);
      for (auto& [key, entry] : at.names) set_entry(held, key, std::move(entry));
    }
    _figures.keeps += keeps;
    if (keeps > 0) ++_figures.syncs;
    count_files();
  }
  void count_files() DANNAN_REQUIRES(_mutex) {
    _figures.segments = _segments.size();
    _figures.file_bytes = 0;
    for (const auto& [index, segment] : _segments) _figures.file_bytes += segment.bytes;
  }

  // ---- Keeping.

  std::optional<Entry> current(Slot slot, const std::string& key, const Stage& stage) const {
    if (const auto at = stage.slots.find(slot); at != stage.slots.end())
      if (const auto found = at->second.names.find(key); found != at->second.names.end()) return found->second;
    Lock lock(_mutex);
    const auto at = _slots.find(slot);
    if (at == _slots.end()) return std::nullopt;
    const auto found = at->second.names.find(key);
    return found == at->second.names.end() ? std::nullopt : std::optional(found->second);
  }

  // The owner's code: what it throws refuses the keep it was called for.
  Bytes summary_of(const Bytes& value) const {
    if (!_codec.summary) {
      const auto digest = dannan::identity::sha256(value);
      return Bytes(digest.bytes.begin(), digest.bytes.end());
    }
    try {
      return _codec.summary(value);
    } catch (const std::exception& error) {
      throw RefusedKeep(std::string("the owner's summary threw: ") + error.what());
    }
  }
  std::optional<Bytes> apply(const Bytes& value, const Bytes& delta) const {
    if (!_codec.apply) return std::nullopt;
    try {
      return _codec.apply(value, delta);
    } catch (const std::exception& error) {
      throw RefusedKeep(std::string("the owner's apply threw: ") + error.what());
    }
  }

  // What `held` changes, by MemoryStore's rules, or nothing with `refusal` saying which names are
  // wanted whole. Writes nothing.
  std::optional<std::vector<Change>> prepare(Slot slot, Held& held, const Stage& stage, Kept& refusal) {
    std::vector<Change> out;
    out.reserve(held.states.size());
    bool too_long = false;
    const auto takes = [&](Change& change, Bytes value) {
      if (value.size() > _options.max_value_bytes) too_long = true;
      auto& entry = change.entry;
      entry.state.has_value = true;
      entry.state.summary = summary_of(value);
      entry.ref.emplace();
      entry.ref->length = value.size();
      if (value.size() <= _options.small_value_bytes) entry.ref->small = value;
      change.adds = Change::Adds::value;
      change.fresh = std::move(value);
    };
    for (size_t i = 0; i < held.states.size(); ++i) {
      auto& change = out.emplace_back();
      change.key = key_of(held.names[i]);
      auto& state = change.entry.state;
      state = std::move(held.states[i]);
      if (state == AcceptorState{}) {
        change.erase = true;
        continue;
      }
      const auto base = std::exchange(state.base, Ballot{});
      auto value = std::exchange(state.value, std::nullopt);
      auto delta = std::exchange(state.delta, std::nullopt);
      const auto before = current(slot, change.key, stage);
      if (delta) {
        std::optional<Bytes> applied;
        if ((before ? before->state.accepted : Ballot{}) == base && _codec.apply)
          applied = apply(before && before->ref ? read_value(*before->ref) : Bytes{}, *delta);
        if (!applied) {
          refusal.need_whole.push_back(i);
          continue;
        }
        const auto size = applied->size();
        takes(change, std::move(*applied));
        if (before && before->ref && worth_a_delta(*before->ref, delta->size(), size)) {
          auto& ref = *change.entry.ref;
          ref = *before->ref;
          ref.small.reset();
          ref.delta_bytes += delta->size();
          ref.length = size;
          change.adds = Change::Adds::delta;
          change.fresh = std::move(*delta);
        }
      } else if (value) {
        takes(change, std::move(*value));
      } else if (!state.has_value) {
        state.summary.clear();
      } else if (before) {
        // Held, not carried: the value and its summary stay as they are.
        state.summary = before->state.summary;
        change.entry.ref = before->ref;
      }
      if (state.summary.size() > dannan::agree::max_summary) too_long = true;
    }
    // Sending it whole would not help, so nothing is asked for again.
    if (too_long) refusal.need_whole.clear();
    if (too_long || !refusal.need_whole.empty()) return std::nullopt;
    return out;
  }

  bool worth_a_delta(const Ref& before, size_t delta, size_t result) const {
    return delta > 0 && delta <= _options.chunk_bytes && delta <= result / 2 && result > _options.small_value_bytes &&
           before.deltas.size() < _options.fold_links && before.delta_bytes + delta <= _options.fold_bytes;
  }

  void post_run() {
    boost::asio::post(_strand, [self = shared_from_this()] { self->run(); });
  }

  // One batch of what is queued, then one step of compaction, then again while there is either.
  void run() {
    keep_batch();
    if (!_failed.load() && wants_compaction()) compact_step();
    if (!_failed.load() && idle()) {
      try {
        write_note();
      } catch (const std::exception& error) {
        fail(error.what());
      }
    }
    {
      Lock lock(_mutex);
      if (_queue.empty() && (_failed.load() || !wants_compaction_locked())) {
        _running = false;
        return;
      }
    }
    post_run();
  }

  bool idle() const {
    Lock lock(_mutex);
    return _queue.empty() && !wants_compaction_locked();
  }

  std::optional<Pending> next_pending() {
    Lock lock(_mutex);
    if (_queue.empty()) return std::nullopt;
    auto out = std::move(_queue.front());
    _queue.pop_front();
    _queued_bytes -= out.bytes;
    return out;
  }

  void keep_batch() {
    std::vector<std::pair<std::function<void(Kept)>, Kept>> answers;
    auto pending = next_pending();
    if (!pending) return;
    Stage stage;
    {
      Lock lock(_mutex);
      stage.floor = _floor;
    }
    uint64_t kept = 0;
    const auto refuse = [&] {
      for (auto& [done, answer] : answers) answer.kept = false;
    };
    try {
      if (!_failed.load()) begin();
      while (pending) {
        auto& [slot, held, done, bytes] = *pending;
        auto& out = answers.emplace_back(std::exchange(done, nullptr), Kept{}).second;
        if (!_failed.load()) {
          try {
            if (auto changes = prepare(slot, held, stage, out)) {
              stage.floor = std::max(stage.floor, held.floor);
              write_keep(slot, held.slot, *changes, stage);
              out.kept = true;
              ++kept;
            }
          } catch (const RefusedKeep& error) {
            out = Kept{};
            _logger.warn(std::string("refused a keep: ") + error.what());
          }
        }
        pending.reset();
        // One segment's worth at most; the rest is the next batch's.
        if (head().bytes + _buffer.size() < _batch_bytes + _options.segment_bytes) pending = next_pending();
      }
      if (kept > 0) {
        end();
        commit(stage, kept);
        _passes = _segments.size();
      }
    } catch (const StorageError& error) {
      refuse();
      if (error.error().kind == ErrorClass::no_room)
        recover_room(error.what());
      else
        fail(error.what());
    } catch (const std::exception& error) {
      refuse();
      fail(error.what());
    }
    // Taken from the queue and never reached: the segment it needed could not be made.
    if (pending && pending->done) answers.emplace_back(std::move(pending->done), Kept{});
    for (auto& [done, answer_] : answers) answer(std::move(done), std::move(answer_));
  }

  void recover_room(const std::string& why) {
    _compacting = false;
    _passes = 0;
    try {
      abandon();
      _logger.warn("refused for want of room: " + why);
    } catch (const std::exception& error) {
      fail(error.what());
    }
  }

  // ---- Compaction, oldest segment first.

  bool wants_compaction() const {
    Lock lock(_mutex);
    return wants_compaction_locked();
  }
  bool wants_compaction_locked() const DANNAN_REQUIRES(_mutex) {
    if (_compacting) return true;
    return _passes > 0 && _segments.size() > 1 && _figures.file_bytes > 2 * _live + _options.segment_bytes;
  }

  void start_compaction() {
    _work.clear();
    _work_at = 0;
    const auto oldest = _segments.begin()->first;
    Lock lock(_mutex);
    for (const auto& [slot, held] : _slots) {
      if (held.segment == oldest) _work.push_back({slot, std::nullopt});
      for (const auto& [key, entry] : held.names)
        if (entry.touches(oldest)) _work.push_back({slot, key});
    }
    _compacting = true;
    if (_passes > 0) --_passes;
  }

  // Copies a few MiB of what the oldest segment still holds; once nothing is left there, drops it.
  void compact_step() {
    try {
      if (!_compacting) start_compaction();
      const auto oldest = _segments.begin()->first;
      begin();
      Stage stage;
      stage.floor = marker_now().floor;
      uint64_t copied = 0;
      while (_work_at < _work.size() && copied < _options.chunk_bytes) {
        const auto slot = _work[_work_at].slot;
        std::vector<Change> changes;
        bool record_there = false;
        for (; _work_at < _work.size() && _work[_work_at].slot == slot && copied < _options.chunk_bytes; ++_work_at) {
          const auto& key = _work[_work_at].key;
          if (!key) {
            Lock lock(_mutex);
            record_there = _slots.at(slot).segment == oldest;
            continue;
          }
          auto entry = current(slot, *key, stage);
          if (!entry || !entry->touches(oldest)) continue;
          auto& change = changes.emplace_back();
          change.key = *key;
          change.entry = std::move(*entry);
          copied += cost_of(*key, change.entry);
          if (auto& ref = change.entry.ref) {
            change.fresh = read_value(*ref);
            change.adds = Change::Adds::value;
            ref->base.clear();
            ref->deltas.clear();
            ref->delta_bytes = 0;
          }
        }
        if (changes.empty() && !record_there) continue;
        SlotState record;
        {
          Lock lock(_mutex);
          record = _slots.at(slot).record;
        }
        write_keep(slot, record, changes, stage);
      }
      if (!stage.slots.empty()) {
        end();
        commit(stage, 0);
      }
      if (_work_at < _work.size()) return;
      auto marker = marker_now();
      const auto next = std::next(_segments.begin());
      marker.oldest = next->first;
      marker.first = next->second.first;
      write_marker(marker);
      _segments.erase(_segments.begin());
      _compacting = false;
      _files.remove(_directory / segment_name(oldest)).or_throw();
      _files.sync_directory(_directory).or_throw();
      Lock lock(_mutex);
      count_files();
    } catch (const StorageError& error) {
      if (error.error().kind == ErrorClass::no_room)
        recover_room(error.what());
      else
        fail(error.what());
    } catch (const std::exception& error) {
      fail(error.what());
    }
  }

  // ---- Opening.

  void open() {
    _files.make_directories(_directory).or_throw();
    _lock = _files.lock(_directory / "lock").or_throw();
    std::map<uint64_t, uint64_t> found;
    uint64_t total = 0;
    for (const auto& entry : _files.list(_directory).or_throw())
      if (const auto index = segment_index(entry.name)) {
        found[*index] = entry.size;
        // A salt alone holds nothing.
        total += entry.size > salt_bytes ? entry.size : 0;
      }
    read_note();
    const auto marker = read_marker();
    _suite.entropy.fill(_opening);
    const bool had_founding = read_founding();
    if (!marker && total == 0 && !_files.stat(_directory / "state")) return open_new(found, had_founding);

    bool lost = !marker;
    std::vector<uint64_t> leftover;
    if (marker) {
      _marker = *marker;
      for (const auto& [index, size] : found)
        if (index < marker->oldest || (index > marker->head && size <= salt_bytes))
          leftover.push_back(index);
        else if (index > marker->head)
          lost = true;
      for (const auto index : leftover) found.erase(index);
      if (found.size() != marker->head - marker->oldest + 1) lost = true;
    }
    for (const auto& [index, size] : found) {
      Segment segment;
      segment.file = _files.open(_directory / segment_name(index), OpenMode::writing()).or_throw();
      segment.bytes = segment.file->size().or_throw();
      // Its salt was synced before the marker named it: a file without one is damaged.
      Bytes salt(salt_bytes);
      if (segment.bytes >= salt_bytes && segment.file->read_at(0, salt).or_throw() == salt_bytes)
        segment.key = key_for(salt, aad_of(index));
      else
        lost = true;
      _segments.emplace(index, std::move(segment));
    }

    auto replay = replay_all(marker, false);
    if (!marker && replay.opened == 0)
      throw std::runtime_error("the acceptor store " + _directory.string() + " does not open with this key, or nothing of it can be read; nothing was changed");
    lost = lost || replay.lost || drop_dangling(replay.frames) > 0;
    if (lost) {
      const auto highest = std::max(replay.highest, replay.vouched);
      replay = replay_all(marker, true);
      const auto dropped = drop_dangling(replay.frames);
      _logger.warn("the acceptor store " + _directory.string() + " has lost state (" + std::to_string(dropped) +
                   " names are known by a value that is gone): it will not vote until it has caught up");
      _next = highest + 1;
    } else {
      auto& newest = head();
      if (newest.bytes > replay.head_end) {
        _logger.info("cut " + std::to_string(newest.bytes - replay.head_end) + " bytes never said to be kept from " + segment_name(head_index()));
        newest.file->truncate(replay.head_end).or_throw();
        newest.bytes = replay.head_end;
      }
      // A process that died before its sync left these in the cache; what is read is answered from.
      // After a sync that failed, the cache may hold them as if clean, and a sync alone would write
      // nothing: they are written again first.
      write_again(newest, replay);
      newest.file->sync().or_throw();
      _next = replay.expected;
    }
    _synced = _next - 1;
    // So did one that died between the marker's rename and its sync leave the name read above.
    _files.sync_directory(_directory).or_throw();
    for (const auto index : leftover) _files.remove(_directory / segment_name(index)).or_throw();
    if (!leftover.empty()) _files.sync_directory(_directory).or_throw();
    if (lost) rewrite(marker ? marker->head : 0);
    load_small();
    write_note();
    _ready.store(_marker.whole);
    Lock lock(_mutex);
    count_files();
    _logger.info("the acceptor store " + _directory.string() + " holds " + std::to_string(_figures.names) + " names in " + std::to_string(_figures.file_bytes) +
                 " bytes" + (_marker.whole ? "" : ", and waits to catch up"));
  }

  // The frames of the newest segment that nothing vouches for, in place.
  void write_again(Segment& newest, const Replay& replay) {
    const auto found = replay.frames.find(head_index());
    if (found == replay.frames.end()) return;
    const auto& frames = found->second;
    const auto skip = replay.vouched < newest.first ? 0 : replay.vouched + 1 - newest.first;
    if (skip >= frames.size()) return;
    Bytes bytes;
    for (auto at = frames[skip].first; at < replay.head_end; at += bytes.size()) {
      bytes.resize(static_cast<size_t>(std::min<uint64_t>(replay.head_end - at, 1 << 20)));
      if (newest.file->read_at(at, bytes).or_throw() != bytes.size()) throw std::runtime_error("a segment file ended before its size");
      newest.file->write_at(at, bytes).or_throw();
    }
  }

  // `had_founding`: that file outlived the log, so the store was opened before and may have voted.
  void open_new(const std::map<uint64_t, uint64_t>& empties, bool had_founding) {
    for (const auto& [index, size] : empties) _files.remove(_directory / segment_name(index)).or_throw();
    // Every directory above, since any of them may have been made just now, or by a start that died.
    for (auto path = _directory; path.has_relative_path() && path != path.parent_path(); path = path.parent_path()) {
      if (path.parent_path().empty()) break;
      const auto synced = _files.sync_directory(path.parent_path());
      if (!synced && synced.error().kind != ErrorClass::denied) synced.or_throw();
    }
    if (_noted > 0 || had_founding)
      _logger.warn("the acceptor store " + _directory.string() + " has lost every file but its " + (_noted > 0 ? "note" : "record of founding") +
                   ": it will not vote until it has caught up");
    // At least one, so that this start and every later one count it as having kept something.
    _synced = had_founding ? std::max<uint64_t>(_noted, 1) : _noted;
    _next = _synced + 1;
    _segments.emplace(1, make_segment(1));
    Marker marker;
    marker.whole = _options.fresh && _synced == 0;
    marker.first = _next;
    marker.synced = _synced;
    write_marker(marker);
    // The host's word alone lets it vote: if this node's disk was replaced or its directory wiped,
    // the space may lose a committed write, and nothing else says so.
    if (marker.whole)
      _logger.warn("the acceptor store " + _directory.string() + " of the space \"" + _space +
                   "\" votes at once, on the word (fresh) that this node id never voted in it; if the node's disk was replaced or wiped, that is "
                   "wrong and a committed write may be lost");
    _ready.store(marker.whole);
    Lock lock(_mutex);
    count_files();
  }

  // Everything read is written again, whole, in new segments: the damage is then behind the marker.
  void rewrite(uint64_t marked_head) {
    const auto index = std::max(marked_head, _segments.empty() ? 0 : head_index()) + 1;
    auto segment = make_segment(index);
    auto marker = marker_now();
    marker.whole = false;
    marker.oldest = _segments.empty() ? index : _segments.begin()->first;
    marker.first = _segments.empty() ? _next : _segments.begin()->second.first;
    marker.head = index;
    write_marker(marker);
    _segments.emplace(index, std::move(segment));
    while (_marker.oldest < index) {
      // A step ends with more to copy, with its segment dropped, or, for want of room or on a
      // fault, with neither.
      const auto oldest = _marker.oldest;
      compact_step();
      if (!_compacting && _marker.oldest == oldest)
        throw std::runtime_error("the acceptor store " + _directory.string() + " could not be written again after a loss");
    }
  }

  std::optional<Marker> read_marker() {
    const auto path = _directory / "state";
    auto opened = _files.open(path, OpenMode::reading());
    if (!opened) {
      if (opened.error().kind == ErrorClass::absent) return std::nullopt;
      throw StorageError(opened.error());
    }
    auto& file = *opened.value();
    Bytes sealed(static_cast<size_t>(std::min<uint64_t>(file.size().or_throw(), 4096)));
    sealed.resize(file.read_at(0, sealed).or_throw());
    const auto plain = open_file(sealed, aad_of(0));
    if (!plain) return std::nullopt;
    Reader in(*plain);
    require_version(in.u8(), path, 0);
    Marker out;
    out.whole = in.u8() != 0;
    out.oldest = in.u64();
    out.first = in.u64();
    out.head = in.u64();
    out.synced = in.u64();
    out.floor = read_ballot(in);
    in.finish();
    return out;
  }

  // Whether the file is there at all. One that does not open binds the store to nothing: the marker
  // still says whether it votes.
  bool read_founding() {
    const auto path = _directory / "founding";
    auto opened = _files.open(path, OpenMode::reading());
    if (!opened) {
      if (opened.error().kind == ErrorClass::absent) return false;
      throw StorageError(opened.error());
    }
    auto& file = *opened.value();
    Bytes sealed(static_cast<size_t>(std::min<uint64_t>(file.size().or_throw(), 4096)));
    sealed.resize(file.read_at(0, sealed).or_throw());
    const auto plain = open_file(sealed, founding_aad());
    if (!plain) {
      _logger.warn(path.string() + " does not open: the store is bound to no act of founding");
      return true;
    }
    Reader in(*plain);
    require_version(in.u8(), path, 0);
    const bool was_opened = in.u8() != 0;
    const auto act = in.fixed<16>();
    if (was_opened) _opened = act;
    const auto count = in.u8();
    for (uint8_t i = 0; i < count; ++i) _bound.push_back(in.fixed<16>());
    in.finish();
    return true;
  }

  static void require_version(uint8_t version, const Path& path, uint64_t offset) {
    if (version < oldest_format || version > format_version)
      throw std::runtime_error(path.string() + " holds, at offset " + std::to_string(offset) + ", format " + std::to_string(version) +
                               ", which this version cannot read; nothing was changed");
  }

  // Reads every segment in order into the index. `everything`: past any gap; otherwise the index
  // stops at the first, and the rest is read for what it says about it.
  Replay replay_all(const std::optional<Marker>& marker, bool everything) {
    {
      Lock lock(_mutex);
      _slots.clear();
      _live = 0;
      _figures.names = 0;
      _floor = marker ? marker->floor : Ballot{};
    }
    Replay out;
    out.expected = marker ? marker->first : 0;
    out.vouched = std::max(_noted, marker ? marker->synced : 0);
    for (auto& [index, segment] : _segments) {
      segment.first = out.expected;
      out.head_end = salt_bytes;
      replay_segment(index, segment, everything, out);
    }
    if (out.expected == 0 || out.expected - 1 < out.vouched) out.lost = true;
    return out;
  }

  void replay_segment(uint64_t index, Segment& segment, bool everything, Replay& out) {
    const auto path = _directory / segment_name(index);
    const auto aad = aad_of(index);
    Window window(*segment.file, segment.bytes);
    uint64_t offset = salt_bytes;
    while (offset < segment.bytes) {
      std::optional<Bytes> plain;
      uint64_t frame_bytes = 0;
      if (segment.bytes - offset > length_bytes + _envelope) {
        const auto word = window.at(offset, length_bytes);
        const uint64_t length = Reader(word).u32();
        frame_bytes = length_bytes + length;
        // Longer than any frame there is: damage, and never read.
        if (length >= _envelope && frame_bytes <= segment.bytes - offset && frame_bytes <= _max_frame)
          plain = open(segment.key, aad, window.at(offset + length_bytes, static_cast<size_t>(length)));
      }
      if (!plain) {
        const auto next = next_frame(segment, aad, offset + 1);
        if (!next) return;
        offset = *next;
        continue;
      }
      try {
        Reader in(*plain);
        const auto version = in.u8();
        require_version(version, path, offset);
        const auto kind = in.u8();
        const auto sequence = in.u64();
        out.vouched = std::max(out.vouched, in.u64());
        out.highest = std::max(out.highest, sequence);
        ++out.opened;
        if (out.expected == 0) out.expected = segment.first = sequence;
        if (!out.gap && sequence != out.expected) {
          out.gap = true;
          if (sequence < out.expected) out.lost = true;
        }
        if (!out.gap) {
          out.expected = sequence + 1;
          out.head_end = offset + frame_bytes;
        }
        if (!out.gap || everything) {
          out.frames[index].emplace_back(offset, frame_bytes);
          if (kind == kind_keep)
            replay_keep(in, version, *plain, {.segment = index, .offset = offset, .frame_bytes = static_cast<uint32_t>(frame_bytes)});
          else if (kind != kind_chunk)
            throw std::runtime_error(path.string() + " holds, at offset " + std::to_string(offset) + ", a frame of kind " + std::to_string(kind) +
                                     ", which this version cannot read; nothing was changed");
        }
      } catch (const dannan::net::DecodeError& error) {
        throw std::runtime_error(path.string() + " holds, at offset " + std::to_string(offset) + ", a frame this version cannot read (" + error.what() +
                                 "); nothing was changed");
      }
      offset += frame_bytes;
    }
  }

  // Only after damage: where a frame opens again, at or after `from`. A window at a time, so a
  // segment of any size costs a window and one frame of memory; no frame is longer than _max_frame.
  std::optional<uint64_t> next_frame(Segment& segment, const Bytes& aad, uint64_t from) const {
    if (segment.key.size() == 0) return std::nullopt;
    Window window(*segment.file, segment.bytes, _max_frame);
    for (uint64_t at = from; at < segment.bytes && segment.bytes - at > length_bytes + _envelope; ++at) {
      const uint64_t length = Reader(window.at(at, length_bytes)).u32();
      if (length < _envelope || length > segment.bytes - at - length_bytes || length_bytes + length > _max_frame) continue;
      if (open(segment.key, aad, window.at(at + length_bytes, static_cast<size_t>(length)))) return at;
    }
    return std::nullopt;
  }

  void replay_keep(Reader& in, uint8_t version, const Bytes& plain, const Piece& frame) {
    const auto slot = in.u32();
    const auto record = read_record(in, version);
    const auto floor = read_ballot(in);
    const auto count = in.u32();
    Lock lock(_mutex);
    _floor = std::max(_floor, floor);
    set_record(slot, record, frame.segment);
    auto& held = _slots.at(slot);
    for (uint32_t i = 0; i < count; ++i) {
      const auto key = key_of(in.view_bytes());
      const auto flags = in.u8();
      if ((flags & flag_held) == 0) {
        set_entry(held, key, std::nullopt);
        continue;
      }
      Entry entry;
      entry.segment = frame.segment;
      auto& state = entry.state;
      state.has_value = (flags & flag_has_value) != 0;
      state.promised = read_ballot(in);
      state.accepted = read_ballot(in);
      state.changed_at = read_ballot(in);
      state.summary = in.bytes();
      const auto ancestors = in.u32();
      for (uint32_t n = 0; n < ancestors; ++n) state.ancestry.push_back(read_ballot(in));
      if ((flags & flag_pieces) != 0) entry.ref = read_ref(in, plain, frame);
      if (entry.ref && !entry.ref->small) {
        // The value left alone by this keep, already in memory.
        const auto before = held.names.find(key);
        if (before != held.names.end() && before->second.ref && before->second.ref->base == entry.ref->base && before->second.ref->deltas == entry.ref->deltas)
          entry.ref->small = std::move(before->second.ref->small);
      }
      set_entry(held, key, std::move(entry));
    }
    in.finish();
  }

  Ref read_ref(Reader& in, const Bytes& plain, const Piece& frame) const {
    Ref out;
    out.length = in.u64();
    out.delta_bytes = in.u64();
    for (auto* pieces : {&out.base, &out.deltas}) {
      const auto count = in.u32();
      for (uint32_t i = 0; i < count; ++i) {
        Piece piece = frame;
        if (in.u8() != 0) {
          piece.length = in.u32();
          piece.at = static_cast<uint32_t>(plain.size() - in.remaining());
          (void)in.view(piece.length);
        } else {
          piece.segment = in.u64();
          piece.offset = in.u64();
          piece.frame_bytes = in.u32();
          piece.at = in.u32();
          piece.length = in.u32();
        }
        pieces->push_back(piece);
      }
    }
    if (out.length <= _options.small_value_bytes && out.deltas.empty()) {
      if (out.base.empty()) {
        out.small.emplace();
      } else if (out.base.size() == 1 && out.base[0].segment == frame.segment && out.base[0].offset == frame.offset) {
        const auto from = plain.begin() + static_cast<std::ptrdiff_t>(out.base[0].at);
        out.small.emplace(from, from + static_cast<std::ptrdiff_t>(out.base[0].length));
      }
    }
    return out;
  }

  // Forgets the names whose value is not whole in the frames read, and says how many: a piece
  // must name a frame read, of the length it says, and lie inside that frame's plaintext; the base
  // pieces sum to the value's length, or, with deltas, the delta pieces to the delta bytes.
  size_t drop_dangling(const std::map<uint64_t, std::vector<std::pair<uint64_t, uint64_t>>>& frames) {
    const auto there = [&](const Piece& piece) {
      const auto found = frames.find(piece.segment);
      if (found == frames.end()) return false;
      const auto& in = found->second;
      const auto at = std::lower_bound(in.begin(), in.end(), std::pair<uint64_t, uint64_t>{piece.offset, 0});
      if (at == in.end() || at->first != piece.offset || at->second != piece.frame_bytes) return false;
      return at->second >= length_bytes + _envelope && static_cast<uint64_t>(piece.at) + piece.length <= at->second - length_bytes - _envelope;
    };
    const auto sum = [](const std::vector<Piece>& pieces) {
      uint64_t out = 0;
      for (const auto& piece : pieces) out += piece.length;
      return out;
    };
    const auto whole = [&](const Ref& ref) {
      if (!std::all_of(ref.base.begin(), ref.base.end(), there) || !std::all_of(ref.deltas.begin(), ref.deltas.end(), there)) return false;
      return ref.deltas.empty() ? sum(ref.base) == ref.length : sum(ref.deltas) == ref.delta_bytes;
    };
    size_t out = 0;
    Lock lock(_mutex);
    for (auto& [slot, held] : _slots) {
      std::vector<std::string> gone;
      for (const auto& [key, entry] : held.names)
        if (entry.ref && !whole(*entry.ref)) gone.push_back(key);
      for (const auto& key : gone) set_entry(held, key, std::nullopt);
      out += gone.size();
    }
    return out;
  }

  // The small values replay met only as a place.
  void load_small() {
    std::vector<std::pair<Slot, std::string>> wanted;
    const auto wants = [&](const Entry& entry) { return entry.ref && !entry.ref->small && entry.ref->length <= _options.small_value_bytes; };
    {
      Lock lock(_mutex);
      for (const auto& [slot, held] : _slots)
        for (const auto& [key, entry] : held.names)
          if (wants(entry)) wanted.emplace_back(slot, key);
    }
    for (const auto& [slot, key] : wanted) {
      const auto entry = current(slot, key, {});
      auto value = read_value(*entry->ref);
      Lock lock(_mutex);
      _slots.at(slot).names.at(key).ref->small = std::move(value);
    }
  }

  dannan::storage::FileSystem& _files;
  const Path _directory;
  const std::shared_ptr<const domain::StorageKey> _key;
  const boost::asio::strand<boost::asio::any_io_executor> _strand;
  const boost::asio::any_io_executor _completions;
  dannan::status::ScopedLogger _logger;
  const Codec _codec;
  const DurableStoreOptions _options;
  const dannan::crypto::Suite& _suite;
  // A frame's nonce and tag, and the longest frame there is.
  const uint64_t _envelope;
  const uint64_t _max_frame;
  const uint64_t _max_queued;
  const std::string _space;
  // Frames sealed, for figures(): an atomic, since seal() runs with or without the lock.
  mutable std::atomic<uint64_t> _seals{0};
  // Every file's associated data but the segment's number.
  Bytes _aad;
  std::unique_ptr<dannan::storage::Lock> _lock;

  Marker _marker;
  // What the file `founding` holds, and this opening's name.
  Token _opening{};
  std::vector<Token> _bound;
  std::optional<Token> _opened;
  // Oldest to newest; the newest is written to.
  std::map<uint64_t, Segment> _segments;
  // Frames sealed and not yet written to the newest segment.
  Bytes _buffer;
  uint64_t _next = 1;
  uint64_t _synced = 0;
  // The last synced sequence the note holds, and where its next copy goes.
  std::unique_ptr<File> _note;
  uint64_t _noted = 0;
  uint64_t _note_at = 0;
  uint64_t _batch_bytes = 0;
  uint64_t _batch_next = 1;
  bool _compacting = false;
  // How many more segments may be compacted before another keep.
  size_t _passes = 0;
  std::vector<Work> _work;
  size_t _work_at = 0;

  std::atomic<bool> _ready{false};
  std::atomic<bool> _failed{false};
  mutable dannan::contract::Mutex _mutex;
  std::map<Slot, SlotHeld> _slots DANNAN_GUARDED_BY(_mutex);
  Ballot _floor DANNAN_GUARDED_BY(_mutex);
  uint64_t _live DANNAN_GUARDED_BY(_mutex) = 0;
  Figures _figures DANNAN_GUARDED_BY(_mutex);
  std::deque<Pending> _queue DANNAN_GUARDED_BY(_mutex);
  // The value and delta bytes of what _queue holds.
  uint64_t _queued_bytes DANNAN_GUARDED_BY(_mutex) = 0;
  bool _running DANNAN_GUARDED_BY(_mutex) = false;
};

DurableStore::DurableStore(Parts parts, Codec codec, DurableStoreOptions options)
    : _core(std::make_shared<Core>(std::move(parts), std::move(codec), options)) {}
DurableStore::~DurableStore() = default;

void DurableStore::load(Slot slot, std::span<const Name> names, bool every, bool values, std::function<void(Held)> done) {
  _core->load(slot, {names.begin(), names.end()}, every, values, std::move(done));
}
void DurableStore::keep(Slot slot, const Held& held, std::function<void(Kept)> done) { _core->keep(slot, held, std::move(done)); }
bool DurableStore::ready() const { return _core->ready(); }
void DurableStore::records(std::function<void(std::vector<std::pair<Slot, SlotState>>)> done) { _core->records(std::move(done)); }
void DurableStore::caught_up() { _core->caught_up(); }
void DurableStore::page(Slot slot, std::optional<Name> after, PageBounds bounds, std::function<void(std::optional<Page>)> done) const {
  _core->page(slot, after, bounds, std::move(done));
}
DurableStore::Figures DurableStore::figures() const { return _core->figures(); }
void DurableStore::founding(std::function<void(Founding)> done) const { _core->founding(std::move(done)); }
void DurableStore::bind(const Token& act, const Token& opening, std::function<void(Founding)> done) { _core->bind(act, opening, std::move(done)); }
void DurableStore::open_for(const Token& act, std::function<void(Founding)> done) { _core->open_for(act, std::move(done)); }

}  // namespace dagda::agree
