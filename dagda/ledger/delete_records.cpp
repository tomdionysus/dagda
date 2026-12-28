//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/delete_records.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dannan/net/codec.h"

namespace dagda::ledger {
namespace {

using contract::NodeId;
using contract::RetentionClass;
using contract::RetentionClock;
using dannan::contract::Lock;
using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

constexpr uint32_t schema = 1;
// A page is under ObjectTrie::value_max, and so is the head of the most pages a clock has.
constexpr size_t page_authors = 512;
// Changes are applied once they come to this, or to one clock, or touch so many clocks: under a journal frame either way, so what is
// applied together is on disk together.
constexpr size_t batch_bytes = 256 * 1024;
constexpr size_t batch_clocks = 64;
constexpr size_t author_bytes = 16 + 8;
constexpr size_t reserved_bytes = 16;

// Page 0 is the clock's head, and clock 0 the totals. The lowest byte goes first in each: the trie parts its keys a byte a level and
// reads none past the last, so keys that differed only at the end could be written and never read.
ObjectId clock_key(uint64_t number, uint64_t page) {
  ObjectId out{};
  for (size_t i = 0; i < 8; ++i) {
    out.bytes[reserved_bytes + i] = static_cast<uint8_t>(number >> (8 * i));
    out.bytes[reserved_bytes + 8 + i] = static_cast<uint8_t>(page >> (8 * i));
  }
  return out;
}

bool reserved(const ObjectId& id) {
  return std::all_of(id.bytes.begin(), id.bytes.begin() + reserved_bytes, [](uint8_t byte) { return byte == 0; });
}

// The key every clock's is at or below.
ObjectId last_clock_key() { return clock_key(UINT64_MAX, UINT64_MAX); }

struct Head {
  uint64_t objects = 0;
  // Each page's first author.
  std::vector<NodeId> pages;
};

Bytes encode_head(const Head& head) {
  Writer out;
  out.u64(head.objects);
  out.u32(static_cast<uint32_t>(head.pages.size()));
  for (const auto& first : head.pages) out.fixed(first.bytes);
  return out.take();
}

Head decode_head(std::span<const uint8_t> bytes) {
  Reader in(bytes);
  Head out;
  out.objects = in.u64();
  const auto pages = in.u32();
  for (uint32_t i = 0; i < pages; ++i) out.pages.push_back(NodeId{in.fixed<16>()});
  in.finish();
  if (!out.objects || out.pages.empty()) throw DecodeError("a deleted object's clock that nothing names, or with no author");
  return out;
}

void read_page(std::span<const uint8_t> bytes, RetentionClock& into) {
  if (bytes.empty() || bytes.size() % author_bytes) throw DecodeError("a deleted object's clock page of a wrong size");
  Reader in(bytes);
  while (in.remaining()) {
    const NodeId author{in.fixed<16>()};
    const auto sequence = in.u64();
    if (!into.emplace(author, sequence).second) throw DecodeError("a deleted object's clock names an author twice");
  }
}

Bytes required(std::optional<Bytes> value) {
  if (!value) throw DecodeError("a deleted object's clock is missing a part");
  return std::move(*value);
}

RetentionClock without(RetentionClock clock, const RetentionClock& over) {
  std::erase_if(clock, [&](const auto& entry) {
    const auto found = over.find(entry.first);
    return found != over.end() && found->second >= entry.second;
  });
  return clock;
}

}  // namespace

struct DeleteRecords::Batch {
  std::vector<ObjectTrie::Change> changes;
  // Clocks new in this batch.
  std::map<uint64_t, RetentionClock> made;
  // How many more objects name each clock, or fewer.
  std::map<uint64_t, int64_t> named;
  Totals totals;
  size_t bytes = 0;
  bool full() const { return bytes >= batch_bytes || named.size() >= batch_clocks; }
};

Bytes DeleteRecords::encode(const Totals& totals) {
  Writer out;
  out.u32(schema);
  out.u64(totals.next_clock);
  out.u64(totals.objects);
  return out.take();
}

Bytes DeleteRecords::encode(const Entry& entry) {
  Writer out;
  out.u64(entry.noted_unix_ms);
  out.u64(entry.clock);
  return out.take();
}

DeleteRecords::Entry DeleteRecords::decode_entry(std::span<const uint8_t> bytes) {
  Reader in(bytes);
  Entry out;
  out.noted_unix_ms = in.u64();
  out.clock = in.u64();
  in.finish();
  if (!out.clock) throw DecodeError("a deleted object's record names no clock");
  return out;
}

DeleteRecords::DeleteRecords(std::filesystem::path dir, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger,
                             dannan::storage::FileSystem& files)
    : _trie(std::move(dir), std::move(key), ObjectTrie::Options{.cache_bytes = 8ULL * 1024 * 1024}, std::move(logger), files) {
  const Lock lock(_mutex);
  const auto totals = _trie.get(clock_key(0, 0));
  if (!totals) {
    if (_trie.size()) throw DecodeError("the deleted objects' records have no totals");
    return;
  }
  Reader in(*totals);
  if (in.u32() != schema) throw DecodeError("unknown schema of the deleted objects' records");
  _totals.next_clock = in.u64();
  _totals.objects = in.u64();
  in.finish();
}

const DeleteRecords::Over& DeleteRecords::over(const ListingHandle& listing) {
  if (_over.listing == listing) return _over;
  Over out{listing, {}};
  std::set<NodeId> shared;
  if (listing) {
    std::set<NodeId> seen;
    for (const auto& [space, coverage] : listing->spaces())
      for (const auto& [author, commit] : coverage.commits) {
        if (!seen.insert(author).second) shared.insert(author);
        if (coverage.says && coverage.own.contains(author)) out.commits.emplace(author, commit);
      }
    // One another space holds its own claims under is over in neither.
    for (const auto& author : shared) out.commits.erase(author);
  }
  _over = std::move(out);
  return _over;
}

RetentionClock DeleteRecords::clock(uint64_t number) const {
  const auto head = decode_head(required(_trie.get(clock_key(number, 0))));
  RetentionClock out;
  for (size_t page = 1; page <= head.pages.size(); ++page) read_page(required(_trie.get(clock_key(number, page))), out);
  return out;
}

void DeleteRecords::apply(Batch& batch) {
  if (batch.changes.empty()) return;
  for (const auto& [number, change] : batch.named) {
    if (!change) continue;
    const auto made = batch.made.find(number);
    if (made != batch.made.end()) {
      Head head{static_cast<uint64_t>(change), {}};
      Writer page;
      size_t in_page = 0;
      const auto close = [&] {
        if (!in_page) return;
        batch.changes.push_back({clock_key(number, head.pages.size()), page.take()});
        page = Writer();
        in_page = 0;
      };
      for (const auto& [author, sequence] : made->second) {
        if (!in_page) head.pages.push_back(author);
        page.fixed(author.bytes);
        page.u64(sequence);
        if (++in_page == page_authors) close();
      }
      close();
      batch.changes.push_back({clock_key(number, 0), encode_head(head)});
      continue;
    }
    auto head = decode_head(required(_trie.get(clock_key(number, 0))));
    if (change < 0 && head.objects < static_cast<uint64_t>(-change)) throw DecodeError("a deleted object's clock counts fewer objects than name it");
    head.objects += static_cast<uint64_t>(change);
    if (head.objects) {
      batch.changes.push_back({clock_key(number, 0), encode_head(head)});
    } else {
      for (size_t page = 0; page <= head.pages.size(); ++page) batch.changes.push_back({clock_key(number, page), std::nullopt});
    }
  }
  batch.changes.push_back({clock_key(0, 0), encode(batch.totals)});
  _trie.apply(batch.changes);
  _totals = batch.totals;
  batch = Batch{};
  batch.totals = _totals;
}

void DeleteRecords::note(std::span<const ObjectId> ids, const RetentionClock& observed, const ListingHandle& listing, uint64_t now_unix_ms) {
  if (observed.empty() || ids.empty()) return;
  const std::set<ObjectId> each(ids.begin(), ids.end());
  const Lock lock(_mutex);
  const auto& covered = over(listing).commits;
  Batch batch;
  batch.totals = _totals;
  // The clock each kind of object goes to: the one it has, if any, and whether the listing names it. Zero for none.
  std::map<std::pair<uint64_t, bool>, uint64_t> goes;
  // The clock made of this delete alone, whole and with the covered authors left out: where an object's earlier
  // clock adds nothing to it, the object goes to the same one.
  const std::array<RetentionClock, 2> alone{without(observed, covered), observed};
  std::array<uint64_t, 2> made_alone{};
  for (const auto& id : each) {
    // No object has it.
    if (reserved(id)) continue;
    std::optional<Entry> held;
    if (const auto value = _trie.get(id)) held = decode_entry(*value);
    const uint64_t had = held ? held->clock : 0;
    const bool named = listing && listing->referenced(RetentionClass::data, id);
    auto found = goes.find({had, named});
    if (found == goes.end()) {
      const auto before = had ? clock(had) : RetentionClock{};
      auto merged = before;
      for (const auto& [author, sequence] : observed) {
        auto& at = merged[author];
        at = std::max(at, sequence);
      }
      if (!named) merged = without(std::move(merged), covered);
      if (merged.size() > clock_authors_max)
        throw std::length_error("the clocks of an object's deletes name " + std::to_string(merged.size()) + " authors, past the bound of " +
                                std::to_string(clock_authors_max));
      uint64_t to = 0;
      if (merged == before) {
        to = had;
      } else if (merged == alone[named] && made_alone[named]) {
        to = made_alone[named];
      } else if (!merged.empty()) {
        if (merged == alone[named]) made_alone[named] = batch.totals.next_clock;
        to = batch.totals.next_clock++;
        batch.bytes += merged.size() * author_bytes;
        batch.made.emplace(to, std::move(merged));
      }
      found = goes.emplace(std::pair{had, named}, to).first;
    }
    const auto to = found->second;
    if (to == had) continue;
    if (to) {
      batch.changes.push_back({id, encode(Entry{held ? held->noted_unix_ms : now_unix_ms, to})});
      ++batch.named[to];
    } else {
      batch.changes.push_back({id, std::nullopt});
    }
    if (had) --batch.named[had];
    if (to && !had) ++batch.totals.objects;
    if (!to && had) --batch.totals.objects;
    batch.bytes += id.bytes.size() + author_bytes;
    if (batch.full()) apply(batch);
  }
  apply(batch);
}

bool DeleteRecords::covers(const ObjectId& id, const contract::RetentionDot& dot) const {
  if (reserved(id)) return false;
  const Lock lock(_mutex);
  const auto value = _trie.get(id);
  if (!value) return false;
  const auto number = decode_entry(*value).clock;
  const auto head = decode_head(required(_trie.get(clock_key(number, 0))));
  const auto after = std::upper_bound(head.pages.begin(), head.pages.end(), dot.origin);
  if (after == head.pages.begin()) return false;
  RetentionClock page;
  read_page(required(_trie.get(clock_key(number, static_cast<uint64_t>(after - head.pages.begin())))), page);
  const auto found = page.find(dot.origin);
  return found != page.end() && found->second >= dot.sequence;
}

size_t DeleteRecords::end(const ListingHandle& listing, size_t limit, uint64_t now_unix_ms, std::chrono::milliseconds grace) {
  if (!limit) return 0;
  const Lock lock(_mutex);
  const auto& covered = over(listing).commits;
  if (!_cursor) _pass = {};
  const auto records = _trie.next(_cursor ? *_cursor : last_clock_key(), limit);
  Batch batch;
  batch.totals = _totals;
  // Whether the listing covers the whole of a clock.
  std::map<uint64_t, bool> whole;
  size_t ended = 0;
  for (const auto& [id, value] : records) {
    const auto entry = decode_entry(value);
    auto found = whole.find(entry.clock);
    if (found == whole.end()) found = whole.emplace(entry.clock, listing && without(clock(entry.clock), covered).empty()).first;
    if (found->second && !listing->referenced(RetentionClass::data, id)) {
      batch.changes.push_back({id, std::nullopt});
      --batch.named[entry.clock];
      --batch.totals.objects;
      ++ended;
      if (batch.full()) apply(batch);
      continue;
    }
    ++_pass.objects;
    if (now_unix_ms > entry.noted_unix_ms && now_unix_ms - entry.noted_unix_ms > static_cast<uint64_t>(grace.count())) ++_pass.past_grace;
    if (!_pass.oldest_unix_ms || entry.noted_unix_ms < _pass.oldest_unix_ms) _pass.oldest_unix_ms = entry.noted_unix_ms;
  }
  apply(batch);
  if (records.size() < limit) {
    _cursor.reset();
    _figures = _pass;
  } else {
    _cursor = records.back().first;
  }
  return ended;
}

uint64_t DeleteRecords::size() const {
  const Lock lock(_mutex);
  return _totals.objects;
}

uint64_t DeleteRecords::clocks() const {
  const Lock lock(_mutex);
  uint64_t out = 0;
  std::optional<ObjectId> after = clock_key(0, 0);
  while (true) {
    const auto page = _trie.next(after, 256);
    for (const auto& [id, value] : page) {
      if (!reserved(id)) return out;
      if (std::all_of(id.bytes.end() - 8, id.bytes.end(), [](uint8_t byte) { return byte == 0; })) ++out;
    }
    if (page.size() < 256) return out;
    after = page.back().first;
  }
}

DeleteRecords::Figures DeleteRecords::figures() const {
  const Lock lock(_mutex);
  return _figures;
}

}  // namespace dagda::ledger
