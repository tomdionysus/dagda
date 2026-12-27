//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/migrate/copies.h"

#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

#include "dagda/ledger/retention.h"
#include "dagda/migrate/manifest.h"
#include "dagda/migrate/manifest_format.h"
#include "dagda/migrate/migrate.h"
#include "dagda/store/local_format.h"
#include "dagda/store/object_id.h"

namespace dagda::migrate {
namespace {

using namespace manifest_format;
using contract::RetentionClass;
using ledger::retention_format::JournalFrame;
using ledger::retention_format::NamedEntry;
using ledger::retention_format::ObjectState;

constexpr size_t id_bytes = 32;
constexpr size_t classes = 2;

size_t index_of(RetentionClass type) { return type == RetentionClass::data ? 0 : 1; }
const char* name_of(size_t type) { return type == 0 ? "DATA" : "CONTROL"; }

// The class a section's objects are of; nothing for the cache, whose copies are not the node's to give.
std::optional<size_t> class_of_store(const std::string& display) {
  if (display.starts_with("objects backend:")) return index_of(RetentionClass::data);
  if (display.starts_with("objects control:")) return index_of(RetentionClass::control);
  return {};
}

size_t class_of_ledger(const std::string& display) {
  return index_of(display.starts_with("claims retention/ledger-control") ? RetentionClass::control : RetentionClass::data);
}

ObjectId id_of(std::span<const uint8_t> key) {
  if (key.size() < id_bytes) throw ManifestDamaged("a manifest names an object by a key too short for its id");
  ObjectId id;
  std::copy_n(key.begin(), id_bytes, id.bytes.begin());
  return id;
}

void sort_unique(std::vector<ObjectId>& ids) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
}

// What one node holds and claims, each sorted, by class.
struct Holdings {
  std::string node;
  std::array<std::vector<ObjectId>, classes> held;
  std::array<std::vector<ObjectId>, classes> claimed;
  std::array<uint64_t, classes> bad{};
};

class Count {
 public:
  Count(const CopyCountOptions& options, CopyCountReport& report) : _options(options), _report(report) {}

  void run(const std::vector<std::filesystem::path>& manifests) {
    if (manifests.empty()) throw MigrationRefused("no manifest to count: one is wanted from every node");
    const uint64_t otherwise = manifests.size() > 1 ? 2 : 1;
    const std::array<uint64_t, classes> wanted{_options.data_copies ? _options.data_copies : otherwise,
                                               _options.control_copies ? _options.control_copies : otherwise};
    for (size_t type = 0; type < classes; ++type)
      if (wanted[type] > manifests.size())
        throw MigrationRefused(std::to_string(wanted[type]) + " copies of each " + name_of(type) + " object are wanted and there are manifests of only " +
                               std::to_string(manifests.size()) + " nodes");
    check_headers(manifests);
    say("counting the good copies on " + std::to_string(manifests.size()) + (manifests.size() == 1 ? " node" : " nodes"));
    std::vector<Holdings> nodes;
    for (const auto& path : manifests) nodes.push_back(read(path));
    for (size_t type = 0; type < classes; ++type) merge(nodes, type, wanted[type], type == 0 ? _report.data : _report.control);
  }

 private:
  void say(const std::string& line) const {
    if (_options.say) _options.say(line);
  }
  void note(std::vector<std::string>& kept, const std::string& line) const {
    if (kept.size() < _options.keep) kept.push_back(line);
    say(line);
  }
  void not_checked(const std::string& node, const std::string& what) {
    ++_report.not_checked_count;
    note(_report.not_checked, "NOT CHECKED node " + node + ": " + what);
  }
  void bad_copy(Holdings& node, size_t type, const std::string& what) {
    ++node.bad[type];
    note(_report.bad_copies, "BAD COPY node " + node.node + " " + name_of(type) + " " + what);
  }

  static void check_headers(const std::vector<std::filesystem::path>& manifests) {
    std::optional<Header> first;
    std::set<std::string> nodes;
    for (const auto& path : manifests) {
      const auto header = SectionStream(path).header();
      if (header.node.empty()) throw MigrationRefused("manifest " + path.string() + " does not say which node it is of");
      if (!nodes.insert(header.node).second)
        throw MigrationRefused("manifest " + path.string() + " is of node " + header.node + ", which another manifest is of: its copies would count twice");
      if (!first) {
        first = header;
        continue;
      }
      if (header.key_check != first->key_check) throw MigrationRefused("manifest " + path.string() + " was made under another cluster key than the first");
      if (header.domain != first->domain) throw MigrationRefused("manifest " + path.string() + " is of another domain than the first");
    }
  }

  Holdings read(const std::filesystem::path& path) {
    // The claims journal comes after the claims it changes, so it is read first.
    std::vector<JournalFrame> frames;
    std::array<std::set<ObjectId>, classes> touched;
    {
      SectionStream stream(path);
      for (; stream.in_section(); stream.next_section())
        for (; stream.item(); stream.next_item()) {
          if (stream.begin().kind != SectionKind::claim_frames) continue;
          try {
            auto frame = ledger::retention_format::decode_frame(stream.item()->value);
            touched[index_of(frame.type)].insert(frame.ids.begin(), frame.ids.end());
            frames.push_back(std::move(frame));
          } catch (const std::exception& error) {
            not_checked(stream.header().node, stream.begin().display + " frame " + std::to_string(number_of(stream.item()->key)) + ": " + error.what());
          }
        }
    }

    SectionStream stream(path);
    Holdings out;
    out.node = stream.header().node;
    Claims claims;
    for (; stream.in_section(); stream.next_section()) {
      const auto& begin = stream.begin();
      if (!begin.not_checked.empty()) not_checked(out.node, begin.display + ": " + begin.not_checked);
      switch (begin.kind) {
        case SectionKind::loose:
          read_loose(stream, out);
          break;
        case SectionKind::pack_records:
          read_packs(stream, out);
          break;
        case SectionKind::claims:
        case SectionKind::named_claims:
          read_claims(stream, touched, claims, out);
          break;
        case SectionKind::not_checked:
          for (; stream.item(); stream.next_item()) {
            const auto& [key, value] = std::tie(stream.item()->key, stream.item()->value);
            not_checked(out.node, std::string(key.begin(), key.end()) + ": " + std::string(value.begin(), value.end()));
          }
          break;
        default:
          break;
      }
      while (stream.item()) stream.next_item();
    }
    replay(frames, claims);
    for (size_t type = 0; type < classes; ++type) {
      for (const auto& [id, state] : claims.plain[type])
        if (!state.adds.empty()) out.claimed[type].push_back(id);
      for (const auto& [id, entries] : claims.named[type])
        if (std::any_of(entries.begin(), entries.end(), [](const NamedEntry& entry) { return entry.claim.claimed != 0; })) out.claimed[type].push_back(id);
      sort_unique(out.claimed[type]);
      sort_unique(out.held[type]);
    }
    return out;
  }

  void read_loose(SectionStream& stream, Holdings& out) {
    const auto type = class_of_store(stream.begin().display);
    if (!type) return;
    for (; stream.item(); stream.next_item()) {
      const auto& key = stream.item()->key;
      const auto id = id_of(key);
      const auto value = decode_loose_value(stream.item()->value);
      // The store takes an empty file for no object.
      if (value.layout == record_empty) continue;
      if (value.layout != stream.header().layout)
        bad_copy(out, *type, store::to_string(id) + ": its file in " + stream.begin().display + " does not open");
      else if (key.size() > id_bytes)
        bad_copy(out, *type, store::to_string(id) + ": its file is at " + std::string(key.begin() + id_bytes, key.end()) + ", where the store does not look");
      else
        out.held[*type].push_back(id);
    }
  }

  // Of an object's records in a store's packs the last decides, as at the store's own start.
  void read_packs(SectionStream& stream, Holdings& out) {
    const auto type = class_of_store(stream.begin().display);
    if (!type) return;
    struct Last {
      ObjectId id;
      bool held = false;
    };
    std::vector<Last> records;
    for (; stream.item(); stream.next_item()) {
      const auto value = decode_pack_value(stream.item()->value);
      if (value.span == span_damaged) bad_copy(out, *type, "a damaged span of " + std::to_string(value.length) + " bytes in " + stream.begin().display);
      if (value.span != span_record) continue;
      if (value.header.type == store::local_format::pack_remove) {
        records.push_back({value.header.id, false});
      } else if (value.header.type == store::local_format::pack_put) {
        const bool good = value.layout == stream.header().layout;
        if (!good) bad_copy(out, *type, store::to_string(value.header.id) + ": a record in " + stream.begin().display + " does not open");
        records.push_back({value.header.id, good});
      }
    }
    std::stable_sort(records.begin(), records.end(), [](const Last& a, const Last& b) { return a.id < b.id; });
    for (size_t i = 0; i < records.size(); ++i)
      if ((i + 1 == records.size() || records[i + 1].id != records[i].id) && records[i].held) out.held[*type].push_back(records[i].id);
  }

  // The claims on what the journal touches, whole: it changes them. Every other is counted as it is read.
  struct Claims {
    std::array<std::map<ObjectId, ObjectState>, classes> plain;
    std::array<std::map<ObjectId, std::vector<NamedEntry>>, classes> named;
  };

  void read_claims(SectionStream& stream, const std::array<std::set<ObjectId>, classes>& touched, Claims& claims, Holdings& out) {
    const auto type = class_of_ledger(stream.begin().display);
    const bool named = stream.begin().kind == SectionKind::named_claims;
    for (; stream.item(); stream.next_item()) {
      const auto key = id_of(stream.item()->key);
      try {
        if (!named) {
          auto state = ledger::retention_format::decode_state(stream.item()->value);
          if (touched[type].contains(key))
            claims.plain[type].emplace(key, std::move(state));
          else if (!state.adds.empty())
            out.claimed[type].push_back(key);
          continue;
        }
        for (auto& entry : ledger::retention_format::decode_named(key, stream.item()->value)) {
          if (touched[type].contains(entry.id))
            claims.named[type][entry.id].push_back(std::move(entry));
          else if (entry.claim.claimed)
            out.claimed[type].push_back(entry.id);
        }
      } catch (const std::exception& error) {
        not_checked(out.node, stream.begin().display + " " + store::to_string(key) + ": " + error.what());
      }
    }
  }

  // As the node's next start would replay it, by the ledger's own rules.
  static void replay(const std::vector<JournalFrame>& frames, Claims& claims) {
    const auto order = [](const NamedEntry& entry) { return std::tie(entry.id, entry.claim.space, entry.claim.kind, entry.claim.author); };
    for (auto& of_class : claims.named)
      for (auto& [id, entries] : of_class)
        std::sort(entries.begin(), entries.end(), [&](const NamedEntry& a, const NamedEntry& b) { return order(a) < order(b); });
    for (const auto& frame : frames) {
      auto& plain = claims.plain[index_of(frame.type)];
      auto& named = claims.named[index_of(frame.type)];
      for (const auto& id : frame.ids) {
        switch (frame.op) {
          case ledger::retention_format::op_add:
            (void)ledger::retention_format::add_claim(plain[id], frame.dot);
            break;
          case ledger::retention_format::op_release:
            if (const auto found = plain.find(id); found != plain.end()) (void)ledger::retention_format::release_claims(found->second, frame.observed);
            break;
          case ledger::retention_format::op_prune:
            // What is left out is what an earlier release had seen: a claim after it is a new one.
            if (const auto found = plain.find(id); found != plain.end() && found->second.adds.empty()) plain.erase(found);
            if (const auto found = named.find(id); found != named.end())
              std::erase_if(found->second, [](const NamedEntry& entry) { return !entry.claim.claimed; });
            break;
          case ledger::retention_format::op_claim_named:
            (void)ledger::retention_format::add_named_claim(named[id], id, frame.claim);
            break;
          case ledger::retention_format::op_release_named:
            if (const auto found = named.find(id); found != named.end())
              for (auto& entry : found->second) (void)ledger::retention_format::release_named_claim(entry.claim, frame.mark);
            break;
          default:
            // A put again claims nothing.
            break;
        }
      }
    }
  }

  static std::string names_of(const std::vector<Holdings>& nodes, const std::vector<size_t>& which) {
    std::string out;
    for (const auto at : which) out += (out.empty() ? "" : ", ") + nodes[at].node;
    return out;
  }

  // Every id any node holds or claims, once, in order.
  void merge(const std::vector<Holdings>& nodes, size_t type, uint64_t wanted, ClassCopies& out) {
    out.name = name_of(type);
    out.wanted = wanted;
    for (const auto& node : nodes) out.nodes.push_back({node.node, node.held[type].size(), 0, node.bad[type]});
    std::vector<size_t> held_at(nodes.size());
    std::vector<size_t> claimed_at(nodes.size());
    std::vector<size_t> holders;
    std::vector<size_t> claimers;
    for (;;) {
      const ObjectId* least = nullptr;
      const auto consider = [&](const std::vector<ObjectId>& ids, size_t at) {
        if (at < ids.size() && (!least || ids[at] < *least)) least = &ids[at];
      };
      for (size_t i = 0; i < nodes.size(); ++i) {
        consider(nodes[i].held[type], held_at[i]);
        consider(nodes[i].claimed[type], claimed_at[i]);
      }
      if (!least) return;
      const auto id = *least;
      holders.clear();
      claimers.clear();
      const auto take = [&](const std::vector<ObjectId>& ids, size_t& at, std::vector<size_t>& into, size_t node) {
        if (at == ids.size() || ids[at] != id) return;
        ++at;
        into.push_back(node);
      };
      for (size_t i = 0; i < nodes.size(); ++i) {
        take(nodes[i].held[type], held_at[i], holders, i);
        take(nodes[i].claimed[type], claimed_at[i], claimers, i);
      }
      if (claimers.empty()) {
        ++out.unclaimed[holders.size()];
        continue;
      }
      ++out.claimed[holders.size()];
      for (auto& node : out.nodes) ++node.lacking;
      for (const auto at : holders) --out.nodes[at].lacking;
      if (holders.size() >= wanted) continue;
      ++(holders.empty() ? out.lost : out.few);
      ++_report.fault_count;
      if (holders.empty())
        note(_report.faults, "LOST " + out.name + " " + store::to_string(id) + ": claimed by " + names_of(nodes, claimers) + " and held by no node");
      else
        note(_report.faults, "FEW " + out.name + " " + store::to_string(id) + ": " + std::to_string(holders.size()) + " of the " + std::to_string(wanted) +
                                 " good copies wanted, on " + names_of(nodes, holders));
    }
  }

  const CopyCountOptions& _options;
  CopyCountReport& _report;
};

std::string spread(const std::map<uint64_t, uint64_t>& objects) {
  if (objects.empty()) return "none";
  std::string out;
  for (const auto& [copies, count] : objects)
    out += (out.empty() ? "" : ", ") + std::to_string(count) + " with " + std::to_string(copies) + (copies == 1 ? " copy" : " copies");
  return out;
}

}  // namespace

bool CopyCountReport::names(std::string_view text) const {
  for (const auto* lines : {&faults, &bad_copies, &not_checked})
    if (std::any_of(lines->begin(), lines->end(), [&](const std::string& line) { return line.find(text) != std::string::npos; })) return true;
  return false;
}

std::string CopyCountReport::summary() const {
  std::string out;
  for (const auto* type : {&data, &control}) {
    out += type->name + ": " + std::to_string(type->wanted) + " good copies wanted; claimed: " + spread(type->claimed) +
           "; claimed by no node: " + spread(type->unclaimed) + "\n";
    for (const auto& node : type->nodes)
      out += "  node " + node.node + ": " + std::to_string(node.held) + " held, " + std::to_string(node.lacking) + " claimed objects not here, " +
             std::to_string(node.bad) + " bad copies\n";
  }
  return out;
}

CopyCountReport count_copies(const std::vector<std::filesystem::path>& manifests, const CopyCountOptions& options) {
  CopyCountReport report;
  Count(options, report).run(manifests);
  return report;
}

}  // namespace dagda::migrate
