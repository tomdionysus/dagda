//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Values that name CONTROL objects (the space reachability design, forced tests 5 and 10,
// the tree's part): every place a value can name one says it, the census counts it, and a
// codec whose two answers differ is refused at the write.

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/heads/reference_census.h"
#include "dagda/heads/tree.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dagda/test/fixtures/tree.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::heads {
namespace {

using ledger::ObjectTrie;
using ledger::ReferenceCounts;
using test::fake_object;
using test::key_of;
using test::logger_into;
using test::RecordingSink;

// Where a value keeps its records.
enum class Kept : uint8_t { in_leaf = 1, in_children = 2, in_spill = 3 };

struct Named {
  bool control = false;
  ObjectId id{};
  bool operator==(const Named&) const = default;
};
constexpr size_t named_bytes = 1 + 32;

struct Naming {
  Kept kept = Kept::in_leaf;
  std::vector<Named> names;
  bool operator==(const Naming&) const = default;
};

// How a codec's mistake shows: what its values say against what its records say.
enum class Fault { none, value_leaves_out, value_adds };

class NamingValues final : public TreeValues<Naming> {
 public:
  explicit NamingValues(Fault fault = Fault::none) : _fault(fault) {}

  void encode(dannan::net::Writer& out, const Naming& value, TreeChildWriter& children) const override {
    out.u8(static_cast<uint8_t>(value.kept));
    out.u32(static_cast<uint32_t>(value.names.size()));
    if (value.names.empty()) return;
    if (value.kept == Kept::in_leaf) {
      out.raw(flat(value.names));
    } else {
      out.fixed(put(value, children).bytes);
    }
  }

  Naming decode(dannan::net::Reader& in, const TreeChildReader& children, bool with_children) const override {
    Naming value;
    value.kept = kept_of(in);
    const auto count = in.u32();
    if (!count) return value;
    if (value.kept == Kept::in_leaf) {
      for (uint32_t i = 0; i < count; ++i) value.names.push_back(named_of(in));
      return value;
    }
    const ObjectId root{in.fixed<32>()};
    if (!with_children) return value;
    if (value.kept == Kept::in_children) {
      Bytes records;
      children.read(root, records, count);
      dannan::net::Reader reader(records);
      while (reader.remaining()) value.names.push_back(named_of(reader));
    } else {
      children.read_spill(root, count, [&](dannan::net::Reader& leaf, uint32_t records) {
        for (uint32_t i = 0; i < records; ++i) value.names.push_back(named_of(leaf));
      });
    }
    return value;
  }

  TreeReferences references(const Naming& value, TreeChildWriter& children) const override {
    TreeReferences out;
    out.items = value.names.size();
    for (const auto& name : value.names) {
      if (!name.control)
        out.data.push_back(name.id);
      else if (_fault != Fault::value_leaves_out)
        out.control.push_back(name.id);
    }
    if (_fault == Fault::value_adds) out.control.push_back(fake_object(999));
    if (value.kept != Kept::in_leaf && !value.names.empty()) (void)put(value, children);
    return out;
  }

  void skip(dannan::net::Reader& in) const override { (void)shape(in); }

  TreeRecordShape shape(dannan::net::Reader& in) const override {
    TreeRecordShape out;
    const auto kept = kept_of(in);
    out.items = in.u32();
    if (!out.items) return out;
    if (kept == Kept::in_children) {
      out.child_root = ObjectId{in.fixed<32>()};
    } else if (kept == Kept::in_spill) {
      out.spill = ObjectId{in.fixed<32>()};
    } else {
      for (uint64_t i = 0; i < out.items; ++i) say(named_of(in), out);
    }
    return out;
  }

  std::span<const uint8_t> child_boundary(std::span<const uint8_t> record) const override { return record.subspan(1, 32); }
  std::optional<ObjectId> child_data(std::span<const uint8_t> record) const override { return child(record, false); }
  std::optional<ObjectId> child_control(std::span<const uint8_t> record) const override { return child(record, true); }

  TreeRecordShape spill_shape(dannan::net::Reader& record) const override {
    TreeRecordShape out;
    say(named_of(record), out);
    return out;
  }

 private:
  static Kept kept_of(dannan::net::Reader& in) {
    const auto kept = in.u8();
    if (kept < 1 || kept > 3) throw DecodeError("bad place for a value's records");
    return static_cast<Kept>(kept);
  }
  static Named named_of(dannan::net::Reader& in) {
    Named out;
    out.control = in.u8() != 0;
    out.id.bytes = in.fixed<32>();
    return out;
  }
  static void say(const Named& name, TreeRecordShape& out) { (name.control ? out.control : out.data).push_back(name.id); }
  static std::optional<ObjectId> child(std::span<const uint8_t> record, bool control) {
    dannan::net::Reader reader(record);
    const auto name = named_of(reader);
    return name.control == control ? std::optional(name.id) : std::nullopt;
  }
  static Bytes flat(const std::vector<Named>& names) {
    dannan::net::Writer writer;
    for (const auto& name : names) {
      writer.u8(name.control ? 1 : 0);
      writer.fixed(name.id.bytes);
    }
    return writer.take();
  }
  static ObjectId put(const Naming& value, TreeChildWriter& children) {
    if (value.kept == Kept::in_children) return children.build(flat(value.names));
    std::vector<Bytes> records;
    for (const auto& name : value.names) records.push_back(flat({name}));
    return children.spill(records);
  }

  const Fault _fault;
};

TreeForm naming_form() {
  TreeForm form;
  form.leaf_magic = {'T', 'N', 'L', '1'};
  form.branch_magic = {'T', 'N', 'B', '1'};
  form.child_leaf_magic = {'T', 'N', 'X', '1'};
  form.child_branch_magic = {'T', 'N', 'Y', '1'};
  form.spill_magic = {'T', 'N', 'S', '1'};
  form.entry_domain = "dagda/test/naming/entry/v1";
  form.branch_domain = "dagda/test/naming/branch/v1";
  form.child_domain = "dagda/test/naming/child/v1";
  form.child_branch_domain = "dagda/test/naming/child-branch/v1";
  form.child_record_bytes = named_bytes;
  return form;
}

using NamingTree = Tree<Naming>;

constexpr Kept every_place[] = {Kept::in_leaf, Kept::in_children, Kept::in_spill};

// Two DATA and two CONTROL objects, all of `seed`'s own.
Naming naming(Kept kept, uint64_t seed) {
  Naming value;
  value.kept = kept;
  for (uint64_t i = 0; i < 4; ++i) value.names.push_back({i % 2 == 1, fake_object(seed * 10 + i)});
  return value;
}

std::set<ObjectId> named_control(const Naming& value) {
  std::set<ObjectId> out;
  for (const auto& name : value.names)
    if (name.control) out.insert(name.id);
  return out;
}

std::set<ObjectId> ids_in(const ObjectTrie::Snapshot& view) {
  std::set<ObjectId> out;
  std::optional<ObjectId> after;
  for (;;) {
    const auto page = view.next(after, 97);
    for (const auto& [id, value] : page) out.insert(id);
    if (page.size() < 97) return out;
    after = page.back().first;
  }
}

struct Bed {
  explicit Bed(const NamingTree& tree)
      : counts(dir.path() / "referenced", key_of(9), 1 << 20, logger_into(sink), ports.files()), census(counts, tree, logger_into(sink)) {}
  test::TestPorts ports;
  dannan::test::TempDir dir;
  std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();
  ReferenceCounts counts;
  ReferenceCensus<Naming> census;
};

// A node says each CONTROL object its values name as named, never as a node to walk into,
// wherever the value keeps the record that names it.
TEST(HeadsTreeControl, ANodeSaysTheControlItsValuesName) {
  const NamingValues values;
  const NamingTree tree(values, naming_form());
  for (const auto kept : every_place) {
    SCOPED_TRACE(static_cast<int>(kept));
    MemoryTreeNodeStore store;
    const auto value = naming(kept, 1);
    const auto root = tree.build({{"k", value}}, store);
    std::vector<ObjectId> nodes;
    tree.collect_nodes(root, store, nodes);
    std::set<ObjectId> named, data, walked;
    for (const auto& id : nodes)
      for (const auto& child : tree.node_children(*store.get(id))) (child.named ? named : child.data ? data : walked).insert(child.id);
    EXPECT_EQ(named, named_control(value));
    EXPECT_EQ(data.size(), 2U);
    for (const auto& id : named_control(value)) EXPECT_FALSE(walked.contains(id));
    // The tree's own nodes are still only its own.
    for (const auto& id : named_control(value)) EXPECT_EQ(std::count(nodes.begin(), nodes.end(), id), 0);
  }
}

// The census counts what the values name beside the tree's nodes, on a walk and when it
// follows; an object goes from the counts with the last value that names it, and not before.
TEST(HeadsTreeControl, TheCensusCountsNamedControlAndLetsItGo) {
  const NamingValues values;
  const NamingTree tree(values, naming_form());
  for (const auto kept : every_place) {
    SCOPED_TRACE(static_cast<int>(kept));
    MemoryTreeNodeStore store;
    const auto shared = naming(kept, 1);
    const auto root = tree.build({{"one", shared}, {"two", shared}, {"three", naming(kept, 2)}}, store);
    Bed bed(tree);
    bed.census.count(root, store);
    const auto holds = [&](const Naming& value) {
      const auto counted = ids_in(bed.counts.views().nodes);
      const auto wanted = named_control(value);
      return std::includes(counted.begin(), counted.end(), wanted.begin(), wanted.end());
    };
    const auto holds_none = [&](const Naming& value) {
      const auto counted = ids_in(bed.counts.views().nodes);
      const auto wanted = named_control(value);
      return std::none_of(wanted.begin(), wanted.end(), [&](const auto& id) { return counted.contains(id); });
    };
    EXPECT_TRUE(holds(shared));
    EXPECT_TRUE(holds(naming(kept, 2)));

    // One of the two values that name them goes, and a new one comes.
    const auto next = tree.update(root, store, {{"one", std::nullopt}, {"four", naming(kept, 4)}});
    bed.census.count(next, store);
    EXPECT_TRUE(holds(shared));
    EXPECT_TRUE(holds(naming(kept, 4)));

    const auto last = tree.update(next, store, {{"two", std::nullopt}});
    bed.census.count(last, store);
    EXPECT_TRUE(holds_none(shared));
    EXPECT_TRUE(holds(naming(kept, 2)));

    Bed walked(tree);
    walked.census.count(last, store);
    EXPECT_EQ(ids_in(bed.counts.views().nodes), ids_in(walked.counts.views().nodes));
  }
}

// What a tree brings beside the one before it: the DATA and the CONTROL its new values name, wherever
// each keeps the record that says so, and nothing of the values gone or standing.
TEST(HeadsTreeControl, TheChangesNameWhatTheNewValuesHoldInEveryPlace) {
  const NamingValues values;
  const NamingTree tree(values, naming_form());
  for (const auto kept : every_place) {
    SCOPED_TRACE(static_cast<int>(kept));
    MemoryTreeNodeStore store;
    const auto before = tree.build({{"goes", naming(kept, 1)}, {"stands", naming(kept, 2)}}, store);
    const auto after = tree.update(before, store, {{"goes", std::nullopt}, {"new", naming(kept, 3)}, {"newer", naming(kept, 4)}});
    const auto changes = tree.changes(before, after, store);
    std::set<ObjectId> data, control;
    for (const uint64_t seed : {uint64_t{3}, uint64_t{4}})
      for (const auto& name : naming(kept, seed).names) (name.control ? control : data).insert(name.id);
    EXPECT_EQ(changes.data, std::vector<ObjectId>(data.begin(), data.end()));
    EXPECT_EQ(changes.control, std::vector<ObjectId>(control.begin(), control.end()));
    std::vector<ObjectId> nodes;
    tree.collect_changes(before, after, store, nodes);
    std::sort(nodes.begin(), nodes.end());
    nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
    EXPECT_EQ(changes.nodes, nodes);
  }
}

// What a write says of itself, or nothing where it was taken.
template <class Write>
std::string refusal_of(const Write& write) {
  try {
    write();
  } catch (const std::logic_error& error) {
    return error.what();
  }
  return {};
}

// A codec whose values say one set of CONTROL objects and whose records say another is
// found at the write, by the key, and not by a collector that believed one of them.
TEST(HeadsTreeControl, ACodecWhoseAnswersDifferIsRefusedNamingTheKey) {
  const NamingValues right;
  const NamingTree good(right, naming_form());
  for (const auto fault : {Fault::value_leaves_out, Fault::value_adds}) {
    const NamingValues wrong(fault);
    const NamingTree tree(wrong, naming_form());
    for (const auto kept : every_place) {
      SCOPED_TRACE(static_cast<int>(kept));
      MemoryTreeNodeStore store;
      const auto built = refusal_of([&] { (void)tree.build({{"the key", naming(kept, 1)}}, store); });
      EXPECT_NE(built.find("the key"), std::string::npos) << built;
      const auto root = good.build({{"a", naming(kept, 2)}}, store);
      const auto updated = refusal_of([&] { (void)tree.update(root, store, {{"the key", naming(kept, 1)}}); });
      EXPECT_NE(updated.find("the key"), std::string::npos) << updated;
    }
  }
  // One whose answers agree is taken, and reads back.
  for (const auto kept : every_place) {
    MemoryTreeNodeStore store;
    const NamingTree::Entries entries{{"the key", naming(kept, 1)}};
    EXPECT_EQ(good.read(good.build(entries, store), store), entries);
  }
}

}  // namespace
}  // namespace dagda::heads
