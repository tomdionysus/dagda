//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Requirements S10, S12, S14, S15, S18, L4 and L21 at the DATA pool: backends
// ranked by capacity placement exactly as Macha ranks them, a refused put
// falling through, backend identity, tickets bound to their process, domain
// and incarnation, presence and the held identity across disks going and
// coming, rebalance, scrub and the sweep with its claim seam.
//
// Moved from Macha (develop 5a06d3c), every assertion kept:
// tests/test_storage_v18.cpp: the StoragePool and placement blocks of
// test_admission_respects_reserve_and_capacity, and the backend half of
// test_unversioned_state_is_refused (its state-layout half is the node's
// identity, which is Dannan's); tests/test_storage_metadata.cpp: the pool
// half of test_storage_pool_and_persistent_cache (its cache half is in
// store_persistent_cache_test); tests/test_invariants.cpp:
// test_rebalance_reads_nothing_with_one_backend_online,
// test_rebalance_never_deletes_last_valid_copy_for_corrupt_preferred_copy,
// test_storage_pool_tokens_name_physical_domain_and_backend_incarnation;
// tests/test_presence.cpp: test_a_backend_offline_and_readopted_leaves_presence_exact,
// test_the_held_identity_names_exactly_what_the_pool_holds,
// test_the_held_identity_is_the_same_on_any_number_of_disks;
// tests/test_baselines.cpp: test_baseline_data_store_has. Macha's cluster
// key file becomes domain v1's known-answer key, its node id file a node id
// handed in. Macha counted syncfs by interposing it, Linux only, so the
// tickets case was skipped elsewhere; here it counts the pool's domains'
// barriers and runs everywhere. The 20 ms sleep that let a modification time
// move is the wall clock stepped instead.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "dagda/contract/id_lookup.h"
#include "dagda/ledger/unreferenced_since.h"
#include "dagda/store/local_format.h"
#include "dagda/store/local_store.h"
#include "dagda/store/object_id.h"
#include "dagda/store/placement.h"
#include "dagda/store/storage_pool.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/identity/crypto.h"
#include "dannan/placement/placement.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using dannan::identity::NodeId;
using test::corrupt_object;
using test::numbered;
using test::object_path;
using test::pattern;
using test::StoreBed;
using test::wait_until;

constexpr uint64_t mib = 1024 * 1024;

NodeId filled(uint8_t byte) {
  NodeId id;
  id.bytes.fill(byte);
  return id;
}

// Macha: test_admission_respects_reserve_and_capacity, its StoragePool block
// (its LocalStore block is in store_local_store_test). A pool falls through
// to a backend with room once the preferred one refuses.
TEST(StoreStoragePool, ARefusedPutFallsThroughToABackendWithRoom) {
  StoreBed bed;
  const auto small = bed.dir.path() / "small";
  const auto large = bed.dir.path() / "large";
  std::filesystem::create_directories(small);
  std::filesystem::create_directories(large);
  auto pool = bed.pool(bed.dir.path() / "state", {{small, 512ULL * 1024, 0}, {large, 16 * mib, 0}}, 0ms);
  std::vector<ObjectId> ids;
  for (size_t i = 0; i < 40; ++i) {
    auto data = pattern(192 * 1024 + i);
    data[0] ^= static_cast<uint8_t>(i);
    const auto id = object_id(data);
    ASSERT_TRUE(pool->put(id, data));
    ids.push_back(id);
  }
  EXPECT_GT(pool->used(), 512ULL * 1024);
  EXPECT_EQ(pool->limit(), 512ULL * 1024 + 16 * mib);
  for (const auto& id : ids) EXPECT_TRUE(pool->valid(id));
}

// A backend that cannot make an object young is no holder of it, whichever way the copy came: it
// goes offline as for any failed write, and the put is confirmed only by another that took it.
TEST(StoreStoragePool, ABackendThatCannotRenewAnObjectIsNotCountedForIt) {
  for (const bool sealed : {false, true}) {
    for (const size_t disks : {1u, 2u}) {
      SCOPED_TRACE(std::string(sealed ? "sealed" : "plain") + ", backends " + std::to_string(disks));
      StoreBed bed;
      test::InterposedLocalStoreFiles files;
      const auto from = bed.pool_services();
      const LocalStore::Services services{from.threads, from.observations, from.progress, from.logger, from.time,
                                          from.wall,    from.file_system,  files,         from.buffers};
      StoragePoolOptions options;
      for (size_t i = 0; i < disks; ++i) {
        const auto disk = bed.dir.path() / ("disk-" + std::to_string(i));
        std::filesystem::create_directories(disk);
        options.backends.push_back({disk, 64 * mib, 0});
      }
      options.durability_batch_window = 0ms;
      options.pack_threshold = 0;
      options.pack_target_size = 0;
      options.ledger_key = bed.node_local;
      StoragePool pool(bed.dir.path() / "state", NodeId::random(), NodeId::random(), options, bed.key, services);
      ASSERT_EQ(pool.online_backends(), disks);
      const auto data = pattern(300 * 1024, 14);
      const auto id = object_id(data);
      ASSERT_TRUE(pool.put(id, data));
      const auto copy = pool.get_sealed(id);
      ASSERT_TRUE(copy.has_value());
      // The first backend asked to renew it cannot; the next, asked to store it, can.
      std::atomic<bool> refused{false};
      files.before([&](test::InterposedLocalStoreFiles::Op op, const std::filesystem::path&) {
        if (op == test::InterposedLocalStoreFiles::Op::set_time) files.refuse_times(!refused.exchange(true));
      });
      EXPECT_EQ(sealed ? pool.put_sealed(id, *copy) : pool.put(id, data), disks == 2);
      EXPECT_TRUE(refused.load());
      EXPECT_EQ(pool.online_backends(), disks - 1);
      EXPECT_EQ(pool.has(id), disks == 2);
      files.before({});
    }
  }
}

// The pool's renewal answers for the pool: what no backend holds, and what the one that holds it could
// not make young, are named alike, and that backend goes offline as for any failed write.
TEST(StoreStoragePool, ARenewalNamesWhatNoBackendMadeYoung) {
  for (const bool fails : {false, true}) {
    SCOPED_TRACE(fails ? "the device sets no time" : "the device is well");
    StoreBed bed;
    test::InterposedLocalStoreFiles files;
    const auto from = bed.pool_services();
    const LocalStore::Services services{from.threads, from.observations, from.progress, from.logger, from.time,
                                        from.wall,    from.file_system,  files,         from.buffers};
    const auto disk = bed.dir.path() / "disk";
    std::filesystem::create_directories(disk);
    StoragePoolOptions options;
    options.backends.push_back({disk, 64 * mib, 0});
    options.durability_batch_window = 0ms;
    options.pack_threshold = 0;
    options.pack_target_size = 0;
    options.ledger_key = bed.node_local;
    StoragePool pool(bed.dir.path() / "state", NodeId::random(), NodeId::random(), options, bed.key, services);
    const auto data = pattern(300 * 1024, 15);
    const auto held = object_id(data);
    const auto absent = object_id(pattern(4096, 16));
    ASSERT_TRUE(pool.put(held, data));
    bed.wall.advance(2h);
    ASSERT_TRUE(pool.older_than(held, 1h));
    files.refuse_times(fails);
    std::vector<ObjectId> expected{absent};
    if (fails) expected.push_back(held);
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(pool.renew(std::vector<ObjectId>{held, absent, held}), expected);
    EXPECT_EQ(pool.online_backends(), fails ? 0u : 1u);
    if (!fails) {
      EXPECT_FALSE(pool.older_than(held, 1h));
    }
  }
}

// Where the backend asked first cannot renew an object, another that holds it can, and the object is
// young.
TEST(StoreStoragePool, ARenewalGoesToTheNextBackendThatHoldsTheObject) {
  StoreBed bed;
  test::InterposedLocalStoreFiles files;
  const auto from = bed.pool_services();
  const LocalStore::Services services{from.threads, from.observations, from.progress, from.logger, from.time, from.wall, from.file_system, files, from.buffers};
  StoragePoolOptions options;
  for (const auto* name : {"disk-0", "disk-1"}) {
    std::filesystem::create_directories(bed.dir.path() / name);
    options.backends.push_back({bed.dir.path() / name, 64 * mib, 0});
  }
  options.durability_batch_window = 0ms;
  options.pack_threshold = 0;
  options.pack_target_size = 0;
  options.ledger_key = bed.node_local;
  const auto data = pattern(300 * 1024, 17);
  const auto id = object_id(data);
  // The second copy is put there by hand, as a disk moved from another pool brings one.
  const auto copy_between = [&] {
    const auto first = test::object_path(bed.dir.path() / "disk-0", id);
    const auto second = test::object_path(bed.dir.path() / "disk-1", id);
    const auto& held = std::filesystem::exists(first) ? first : second;
    const auto& lacking = std::filesystem::exists(first) ? second : first;
    std::filesystem::create_directories(lacking.parent_path());
    std::filesystem::copy_file(held, lacking);
  };
  const auto node = NodeId::random();
  {
    StoragePool pool(bed.dir.path() / "state", node, NodeId::random(), options, bed.key, services);
    ASSERT_TRUE(pool.put(id, data));
  }
  ASSERT_NO_FATAL_FAILURE(copy_between());
  StoragePool pool(bed.dir.path() / "state", node, NodeId::random(), options, bed.key, services);
  ASSERT_EQ(pool.online_backends(), 2u);
  bed.wall.advance(2h);
  std::atomic<bool> refused{false};
  files.before([&](test::InterposedLocalStoreFiles::Op op, const std::filesystem::path&) {
    if (op == test::InterposedLocalStoreFiles::Op::set_time) files.refuse_times(!refused.exchange(true));
  });
  EXPECT_TRUE(pool.renew(std::vector<ObjectId>{id}).empty());
  EXPECT_TRUE(refused.load());
  EXPECT_EQ(pool.online_backends(), 1u);
  EXPECT_FALSE(pool.older_than(id, 1h));
  files.before({});
}

// A put's class goes with it to the backend that takes it, and the pool answers for whichever holds it.
TEST(StoreStoragePool, APutsClassGoesToTheBackendThatTakesIt) {
  StoreBed bed;
  const auto first = bed.dir.path() / "first";
  const auto second = bed.dir.path() / "second";
  std::filesystem::create_directories(first);
  std::filesystem::create_directories(second);
  auto pool = bed.pool(bed.dir.path() / "state", {{first, 16 * mib, 0}, {second, 16 * mib, 0}}, 0ms);
  ASSERT_TRUE(wait_until([&] { return pool->held_view().identity.complete; }));
  const ledger::HeldClasses one{.unknown = false, .stored_kind = false, .names = {"one"}};
  for (size_t i = 0; i < 8; ++i) {
    auto data = pattern(100 * 1024 + i);
    const auto id = object_id(data);
    if (i % 2)
      ASSERT_TRUE(pool->put_deferred_in_place(id, data, ledger::PutClasses::written("one")));
    else
      ASSERT_TRUE(pool->put(id, data, ledger::PutClasses::written("one")));
    EXPECT_EQ(pool->classes(id), one);
  }
  EXPECT_EQ(pool->classes(object_id(pattern(5))), std::nullopt);
}

// A class name no ledger can keep is the caller's fault, not a backend's: refused, and no backend
// goes offline for it.
TEST(StoreStoragePool, AClassNameTooLongTakesNoBackendOffline) {
  StoreBed bed;
  const auto disk = bed.dir.path() / "disk";
  std::filesystem::create_directories(disk);
  auto pool = bed.pool(bed.dir.path() / "state", {{disk, 16 * mib, 0}}, 0ms);
  const auto data = pattern(100 * 1024);
  const auto id = object_id(data);
  const auto too_long = ledger::PutClasses::written(std::string(ledger::HeldLedger::max_class_name + 1, 'a'));
  EXPECT_THROW(pool->put(id, data, too_long), std::invalid_argument);
  EXPECT_THROW(pool->put_deferred(id, data, too_long), std::invalid_argument);
  EXPECT_THROW(pool->put_sealed(id, LocalStore::SealedObject{}, too_long), std::invalid_argument);
  EXPECT_FALSE(pool->has(id));
  EXPECT_TRUE(pool->put(id, data));
}

// Macha: test_admission_respects_reserve_and_capacity, its placement block,
// through the store's scheme: one copy's logical capacity is the sum of the
// nodes, not the smallest.
TEST(StoreStoragePool, OneCopysLogicalCapacityIsTheSumOfTheNodes) {
  auto small_id = NodeId{};
  small_id.bytes[0] = 1;
  auto large_id = NodeId{};
  large_id.bytes[0] = 2;
  const uint64_t small = 1ULL * 1024 * 1024 * 1024;
  const uint64_t large = 2ULL * 1024 * 1024 * 1024 * 1024;
  EXPECT_EQ(dannan::placement::logical_capacity({placement_candidate(small_id, small), placement_candidate(large_id, large)}, 1, capacity_advert),
            small + large);
}

// Known answers, computed outside both codebases from Macha's
// capacity_placement_nodes with one copy (cluster/placement.cpp:333-346):
// SHA-256 over the id's first four bytes, "macha/data-fallback/v7" and the
// backend's token; u = (first eight bytes + 1) / (2^64 + 1); score -ln(u) /
// capacity (a capacity of zero weighs 1); lowest first, ties to the lower
// token. Computed at 60 digits; the closest two scores differ by 0.28%, so
// no rounding of the score can reorder them.
TEST(StoreStoragePool, RanksBackendsAsMachaDoes) {
  const std::vector<dannan::membership::NodeRecord> backends{placement_candidate(filled(0x11), 1ULL << 30), placement_candidate(filled(0x22), 2ULL << 30),
                                                             placement_candidate(filled(0x33), 4ULL << 30), placement_candidate(filled(0x44), 0)};
  const std::vector<std::vector<uint8_t>> expected{
      {0x22, 0x33, 0x11, 0x44}, {0x33, 0x22, 0x11, 0x44}, {0x33, 0x11, 0x22, 0x44}, {0x33, 0x11, 0x22, 0x44},
      {0x33, 0x11, 0x22, 0x44}, {0x11, 0x33, 0x22, 0x44}, {0x33, 0x22, 0x11, 0x44}, {0x33, 0x11, 0x22, 0x44},
  };
  for (size_t i = 0; i < expected.size(); ++i) {
    const auto text = "dagda placement known answer " + std::to_string(i);
    const auto id = object_id({reinterpret_cast<const uint8_t*>(text.data()), text.size()});
    const auto order = data_order(id.bytes, backends, 1);
    ASSERT_EQ(order.size(), expected[i].size()) << i;
    for (size_t rank = 0; rank < order.size(); ++rank) EXPECT_EQ(order[rank], filled(expected[i][rank])) << "object " << i << " rank " << rank;
  }
  EXPECT_EQ(object_id({reinterpret_cast<const uint8_t*>("dagda placement known answer 0"), 30}).bytes[0], 0x15);
  // The scheme is the store's own and has no default in Dannan.
  EXPECT_EQ(data_scheme().fallback_salt, "macha/data-fallback/v7");
  EXPECT_EQ(data_scheme().extra_domain_salt, "macha/data-extra-domain/v7");
  EXPECT_EQ(data_scheme().capacity_advert, capacity_advert);
}

// The pool puts each object on the backend it ranks first when that one
// takes it.
TEST(StoreStoragePool, AnObjectLandsOnItsFirstRankedBackend) {
  StoreBed bed;
  const auto a = bed.dir.path() / "a";
  const auto b = bed.dir.path() / "b";
  std::filesystem::create_directories(a);
  std::filesystem::create_directories(b);
  auto pool = bed.pool(bed.dir.path() / "state", {{a, 64 * mib, 0}, {b, 192 * mib, 0}});
  ASSERT_EQ(pool->online_backends(), 2u);
  // The tokens the pool adopted, from the markers it wrote.
  const auto token_of = [](const std::filesystem::path& backend) {
    std::ifstream in(backend / ".macha.backend");
    std::string version, node, token;
    in >> version >> node >> token;
    return NodeId::parse(token).value();
  };
  const std::vector<dannan::membership::NodeRecord> candidates{placement_candidate(token_of(a), 64 * mib), placement_candidate(token_of(b), 192 * mib)};
  for (uint64_t n = 0; n < 64; ++n) {
    const auto bytes = numbered(n);
    const auto id = object_id(bytes);
    ASSERT_TRUE(pool->put(id, bytes));
    const auto first = data_order(id.bytes, candidates, 1).front() == token_of(a) ? a : b;
    EXPECT_TRUE(std::filesystem::exists(object_path(first, id))) << n;
    EXPECT_FALSE(std::filesystem::exists(object_path(first == a ? b : a, id))) << n;
  }
}

// The one layout's marker for domain v1, byte for byte: what the pool
// writes for an empty directory it adopts, and what it accepts that the
// migration wrote (the key check was computed outside Dagda, Python's hmac,
// build/kat/step6b). Macha's own v18 marker is refused with a reason naming
// dagda-migrate and the state, and nothing on that disk changes: the
// migration is manual (the maintainer, 2026-11-04 night).
TEST(StoreStoragePool, TheBackendMarkerIsLayoutV19sAndMachasIsRefused) {
  StoreBed bed;
  const auto state = bed.dir.path() / "state";
  const auto fresh = bed.dir.path() / "fresh";
  const auto migrated = bed.dir.path() / "migrated";
  const auto machas = bed.dir.path() / "machas";
  std::filesystem::create_directories(fresh);
  std::filesystem::create_directories(migrated);
  std::filesystem::create_directories(machas);
  const auto node = filled(0xab);
  const auto token = filled(0xcd);
  const std::string migrated_marker =
      "dagda-backend-v19 abababababababababababababababab cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd 827b07101d79d9d84a433d8e9cb262ca 96fe387af04a9cdb77b3cd0086f4b356\n";
  const std::string machas_marker = "macha-backend-v18 abababababababababababababababab cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd\n";
  std::ofstream(migrated / ".macha.backend") << migrated_marker;
  std::ofstream(machas / ".macha.backend") << machas_marker;

  auto pool = bed.pool(state, {{fresh, 64 * mib, 0}, {migrated, 64 * mib, 0}, {machas, 64 * mib, 0}}, 500ms, node);
  EXPECT_EQ(pool->online_backends(), 2u);
  EXPECT_TRUE(test::saw(*bed.sink, "dagda-migrate --state " + state.string()));

  const auto read = [](const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
  };
  const auto marker = read(fresh / ".macha.backend");
  ASSERT_EQ(marker.size(), 17u + 1 + 32 + 1 + 32 + 1 + 32 + 1 + 32 + 1);
  EXPECT_EQ(marker.substr(0, 51), "dagda-backend-v19 abababababababababababababababab ");
  EXPECT_TRUE(NodeId::parse(marker.substr(51, 32)).has_value());
  EXPECT_EQ(marker.substr(84, 32), "827b07101d79d9d84a433d8e9cb262ca");
  EXPECT_EQ(marker.back(), '\n');
  EXPECT_EQ(backend_key_check(*bed.key, domain::domain_v1, token), "96fe387af04a9cdb77b3cd0086f4b356");

  // Mirrored under the state, named by the SHA-256 of the backend's path;
  // the refused disk gets no mirror and keeps its marker.
  EXPECT_EQ(read(backend_identity_path(state, fresh)), marker);
  EXPECT_EQ(read(backend_identity_path(state, migrated)), migrated_marker);
  EXPECT_EQ(read(migrated / ".macha.backend"), migrated_marker);
  EXPECT_FALSE(std::filesystem::exists(backend_identity_path(state, machas)));
  EXPECT_EQ(read(machas / ".macha.backend"), machas_marker);
  // The held ledger is named by the disk's token.
  EXPECT_TRUE(std::filesystem::exists(state / "ledger" / ("data-" + dannan::identity::to_string(token))));
}

// Requirement S12: a disk of another node, the wrong disk where a known one
// was, and a non-empty unmarked directory each stay offline; an empty one is
// adopted.
TEST(StoreStoragePool, ABackendThatIsNotThisNodesDiskIsRefused) {
  StoreBed bed;
  const auto state = bed.dir.path() / "state";
  const auto disk = bed.dir.path() / "disk";
  const auto other = bed.dir.path() / "other";
  std::filesystem::create_directories(disk);
  std::filesystem::create_directories(other);
  const auto node = filled(0x01);
  {
    auto pool = bed.pool(state, {{disk, 64 * mib, 0}}, 500ms, node);
    ASSERT_EQ(pool->online_backends(), 1u);
  }
  {
    // Another node's pool will not take it.
    auto pool = bed.pool(bed.dir.path() / "other-state", {{disk, 64 * mib, 0}}, 500ms, filled(0x02));
    EXPECT_EQ(pool->online_backends(), 0u);
    EXPECT_TRUE(pool->degraded());
  }
  {
    // A different disk mounted where this node's was.
    auto pool = bed.pool(bed.dir.path() / "other-disk-state", {{other, 64 * mib, 0}}, 500ms, node);
    ASSERT_EQ(pool->online_backends(), 1u);
  }
  std::filesystem::rename(disk, bed.dir.path() / "disk.away");
  std::filesystem::rename(other, disk);
  {
    auto pool = bed.pool(state, {{disk, 64 * mib, 0}}, 500ms, node);
    EXPECT_EQ(pool->online_backends(), 0u);
  }
  // The known disk's marker gone: refused, not re-adopted.
  std::filesystem::remove(disk / ".macha.backend");
  {
    auto pool = bed.pool(state, {{disk, 64 * mib, 0}}, 500ms, node);
    EXPECT_EQ(pool->online_backends(), 0u);
  }
}

// Macha: test_unversioned_state_is_refused, its backend half. A non-empty
// unversioned DATA backend leaves the pool up with that backend offline, and
// the plane says it is degraded rather than ready.
TEST(StoreStoragePool, ANonEmptyUnversionedBackendIsRefused) {
  StoreBed bed;
  const auto old_data = bed.dir.path() / "old-data";
  std::filesystem::create_directories(old_data / "objects");
  std::ofstream(old_data / "objects" / "legacy") << "old namespace";
  auto pool = bed.pool(bed.dir.path() / "state", {{old_data, 8 * mib, 0}});
  EXPECT_EQ(pool->online_backends(), 0u);
  EXPECT_EQ(pool->limit(), 0u);
  EXPECT_TRUE(pool->degraded());
  EXPECT_FALSE(std::filesystem::exists(old_data / ".macha.backend"));

  // An edge node with no backends is not degraded: it holds nothing by
  // design.
  auto edge = bed.pool(bed.dir.path() / "edge-state", {});
  EXPECT_FALSE(edge->degraded());
  EXPECT_EQ(edge->limit(), 0u);
}

// Macha (tests/test_storage_metadata.cpp): test_storage_pool_and_persistent_cache,
// its pool half. Puts and gets over two disks; a resumable traversal; scrub,
// rebalance and the sweep in bounded slices that yield; a re-put reaffirms
// age; a third disk added live and rebalanced onto; a disk away and back
// keeps its weight; a backend removed and re-added live; placement weighted
// by capacity.
TEST(StoreStoragePool, PoolsSpreadTraverseSweepAndRebalance) {
  StoreBed bed;
  const auto state = bed.dir.path() / "state";
  const auto disk1 = bed.dir.path() / "disk1";
  const auto disk2 = bed.dir.path() / "disk2";
  const auto disk3 = bed.dir.path() / "disk3";
  std::filesystem::create_directories(disk1);
  std::filesystem::create_directories(disk2);
  std::filesystem::create_directories(disk3);

  const auto node = NodeId::random();
  auto pool = bed.pool(state, {{disk1, 64 * mib}, {disk2, 64 * mib}}, 500ms, node);
  EXPECT_EQ(pool->online_backends(), 2u);
  EXPECT_EQ(pool->limit(), 128 * mib);

  std::vector<std::pair<ObjectId, Bytes>> objects;
  for (size_t i = 0; i < 32; ++i) {
    auto data = pattern(128 * 1024 + i);
    data[0] ^= static_cast<uint8_t>(i);
    const auto id = object_id(data);
    ASSERT_TRUE(pool->put(id, data));
    objects.emplace_back(id, std::move(data));
  }
  for (const auto& [id, data] : objects) {
    const auto got = pool->get(id);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(*got, data);
  }

  // Maintenance traversal is resumable. A one-object slice must not rebuild
  // or consume the whole object namespace, and a complete pass visits every
  // physical object without blocking foreground pool operations.
  {
    StoragePool::Cursor cursor;
    std::set<ObjectId> seen;
    bool complete = false;
    size_t calls = 0;
    while (!complete && calls++ < 256) {
      const auto id = pool->next_object(cursor, complete);
      if (id) seen.insert(*id);
    }
    EXPECT_TRUE(complete);
    EXPECT_EQ(seen.size(), objects.size());
  }
  {
    size_t slices = 0;
    bool complete = false;
    while (!complete && slices++ < 256) {
      const auto step = pool->scrub_step(0, 1);
      EXPECT_LE(step.objects, 1u);
      complete = step.complete;
    }
    EXPECT_TRUE(complete);
    EXPECT_GT(slices, 1u);
  }
  {
    const auto yielded = pool->rebalance_step(0, 1, [] { return true; });
    EXPECT_TRUE(yielded.yielded);
    EXPECT_EQ(yielded.objects, 0u);
    EXPECT_EQ(yielded.bytes, 0u);
  }

  // The sweep is a separate bounded physical cursor. It keeps live and
  // recently retired objects, ignores young uncommitted ones, and removes an
  // old orphan with no committed reference or tombstone.
  const auto put_gc_object = [&](uint8_t tag) {
    auto data = pattern(96 * 1024 + tag);
    data[0] ^= tag;
    const auto id = object_id(data);
    EXPECT_TRUE(pool->put(id, data));
    return std::pair<ObjectId, Bytes>{id, std::move(data)};
  };
  const auto gc_live = put_gc_object(0x31).first;
  const auto gc_protected = put_gc_object(0x32).first;
  const auto gc_orphan = put_gc_object(0x33).first;
  const auto gc_young = put_gc_object(0x34).first;
  const auto age_object = [&](const ObjectId& id) {
    for (const auto& disk : {disk1, disk2}) {
      const auto path = object_path(disk, id);
      if (std::filesystem::exists(path)) std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now() - 48h);
    }
  };
  age_object(gc_live);
  age_object(gc_protected);
  age_object(gc_orphan);

  std::vector<ObjectId> gc_live_set{gc_live};
  std::vector<ObjectId> gc_protected_set{gc_protected};
  bool gc_complete = false;
  size_t gc_slices = 0;
  uint64_t gc_reclaimed = 0;
  while (!gc_complete && gc_slices++ < 256) {
    const auto step = pool->gc_step(gc_live_set, gc_protected_set, 24h, 3);
    EXPECT_LE(step.objects, 3u);
    gc_reclaimed += step.bytes;
    gc_complete = step.complete;
  }
  EXPECT_TRUE(gc_complete);
  EXPECT_GT(gc_slices, 1u);
  EXPECT_GT(gc_reclaimed, 0u);
  EXPECT_TRUE(pool->has(gc_live));
  EXPECT_TRUE(pool->has(gc_protected));
  EXPECT_FALSE(pool->has(gc_orphan));
  EXPECT_TRUE(pool->has(gc_young));
  const auto gc_yielded = pool->gc_step(gc_live_set, gc_protected_set, 24h, 1, [] { return true; });
  EXPECT_TRUE(gc_yielded.yielded);
  EXPECT_EQ(gc_yielded.objects, 0u);

  // Re-putting an identical hash reaffirms its physical age, so a new
  // uncommitted write cannot reuse an old orphan about to be collected.
  const auto gc_reaffirmed_object = put_gc_object(0x35);
  const auto gc_reaffirmed = gc_reaffirmed_object.first;
  age_object(gc_reaffirmed);
  EXPECT_TRUE(pool->older_than(gc_reaffirmed, 24h));
  ASSERT_TRUE(pool->put(gc_reaffirmed, gc_reaffirmed_object.second));
  EXPECT_FALSE(pool->older_than(gc_reaffirmed, 24h));

  // A third disk added live, and local placement migrated onto it without
  // changing the node's identity or replica accounting.
  pool->reconfigure({{disk1, 64 * mib}, {disk2, 64 * mib}, {disk3, 64 * mib}});
  pool->refresh();
  EXPECT_EQ(pool->online_backends(), 3u);
  (void)pool->rebalance_once();
  size_t on_disk3 = 0;
  for (const auto& [id, _] : objects) on_disk3 += std::filesystem::exists(object_path(disk3, id)) ? 1 : 0;
  EXPECT_GT(on_disk3, 0u);

  // A temporary disappearance does not change placement weight: the node
  // falls back to the surviving disks without remapping the pool, and the
  // returning disk resumes its share as rebalance converges.
  const auto parked = bed.dir.path() / "disk2.offline";
  std::filesystem::rename(disk2, parked);
  pool->refresh();
  EXPECT_EQ(pool->online_backends(), 2u);
  EXPECT_EQ(pool->limit(), 192 * mib);
  // Macha checked here that the node's id was unchanged; the node id is
  // handed in and fixed for the pool's life.
  std::filesystem::rename(parked, disk2);
  pool->refresh();
  EXPECT_EQ(pool->online_backends(), 3u);
  (void)pool->rebalance_once();

  // Removing a backend from the configuration and adding it back is live too.
  pool->reconfigure({{disk1, 64 * mib}, {disk2, 64 * mib}});
  pool->refresh();
  EXPECT_EQ(pool->online_backends(), 2u);
  EXPECT_EQ(pool->limit(), 128 * mib);
  pool->reconfigure({{disk1, 64 * mib}, {disk2, 64 * mib}, {disk3, 64 * mib}});
  pool->refresh();
  EXPECT_EQ(pool->online_backends(), 3u);

  // Local placement is weighted by capacity: a backend eight times larger
  // takes overwhelmingly more objects, and live free space plays no part.
  const auto small_disk = bed.dir.path() / "weighted-small";
  const auto large_disk = bed.dir.path() / "weighted-large";
  std::filesystem::create_directories(small_disk);
  std::filesystem::create_directories(large_disk);
  auto weighted = bed.pool(bed.dir.path() / "weighted-state", {{small_disk, 8 * mib}, {large_disk, 64 * mib}});
  size_t small_objects = 0;
  size_t large_objects = 0;
  for (size_t i = 0; i < 512; ++i) {
    auto data = pattern(1024 + i);
    data[0] ^= static_cast<uint8_t>(i);
    data[1] ^= static_cast<uint8_t>(i >> 8U);
    const auto id = object_id(data);
    ASSERT_TRUE(weighted->put(id, data));
    small_objects += std::filesystem::exists(object_path(small_disk, id)) ? 1 : 0;
    large_objects += std::filesystem::exists(object_path(large_disk, id)) ? 1 : 0;
  }
  EXPECT_EQ(small_objects + large_objects, 512u);
  EXPECT_GT(large_objects, small_objects * 5);
}

// Macha: test_rebalance_reads_nothing_with_one_backend_online. With one
// backend there is nowhere to move an object: rebalance says it is complete
// without reading the store.
TEST(StoreStoragePool, RebalanceReadsNothingWithOneBackendOnline) {
  StoreBed bed;
  const auto only = bed.dir.path() / "only";
  std::filesystem::create_directories(only);
  auto pool = bed.pool(bed.dir.path() / "pool-state", {{only, 64 * mib}});
  ASSERT_TRUE(wait_until([&] { return pool->online_backends() == 1; }));
  for (uint8_t i = 0; i < 8; ++i) {
    const auto bytes = pattern(4096, i);
    ASSERT_TRUE(pool->put(object_id(bytes), bytes));
  }
  const auto step = pool->rebalance_step(8 * mib, 64);
  EXPECT_TRUE(step.complete);
  EXPECT_EQ(step.objects, 0u);
  EXPECT_EQ(step.bytes, 0u);
}

// Macha: test_rebalance_never_deletes_last_valid_copy_for_corrupt_preferred_copy.
TEST(StoreStoragePool, RebalanceNeverDeletesTheLastValidCopyForACorruptPreferredOne) {
  StoreBed bed;
  const auto a = bed.dir.path() / "a";
  const auto b = bed.dir.path() / "b";
  std::filesystem::create_directories(a);
  std::filesystem::create_directories(b);
  const auto bytes = pattern(96 * 1024, 10);
  const auto id = object_id(bytes);
  const auto pool_state = bed.dir.path() / "pool-state";
  const auto pool_node = NodeId::random();
  const std::vector<StorageBackendOptions> backends{{a, 64 * mib}, {b, 64 * mib}};

  // Initialise backend identity while the stores are empty, then seed objects
  // through LocalStore, so reopening the pool sees validly formatted media.
  {
    auto initialise = bed.pool(pool_state, backends, 500ms, pool_node);
    ASSERT_TRUE(wait_until([&] { return initialise->online_backends() == 2; }));
  }
  {
    auto sa = bed.open(a, LocalStoreOptions::loose_only(64 * mib));
    auto sb = bed.open(b, LocalStoreOptions::loose_only(64 * mib));
    ASSERT_TRUE(wait_until([&] { return sa->scan_complete() && sb->scan_complete(); }));
    ASSERT_TRUE(sa->put(id, bytes));
    ASSERT_TRUE(sb->put(id, bytes));
  }

  auto pool = bed.pool(pool_state, backends, 500ms, pool_node);
  ASSERT_TRUE(wait_until([&] { return pool->online_backends() == 2; }));

  // A pool put reaffirms (touches) only the preferred backend.
  const auto a_before = std::filesystem::last_write_time(object_path(a, id));
  bed.wall.advance(1s);
  ASSERT_TRUE(pool->put(id, bytes));
  const auto a_after = std::filesystem::last_write_time(object_path(a, id));
  const auto preferred = a_after != a_before ? a : b;
  const auto secondary = preferred == a ? b : a;
  ASSERT_TRUE(std::filesystem::exists(object_path(secondary, id)));

  corrupt_object(preferred, id);
  for (int i = 0; i < 8; ++i) {
    if (pool->rebalance_step(8 * mib, 8).complete) break;
  }

  // Rebalance must not remove the last valid copy until the repaired
  // preferred replica has passed strong validation.
  EXPECT_TRUE(std::filesystem::exists(object_path(secondary, id)) || pool->valid(id));
  bool readable = false;
  try {
    const auto data = pool->get(id);
    readable = data && *data == bytes;
  } catch (...) {
    readable = false;
  }
  EXPECT_TRUE(readable);
}

// Macha: test_storage_pool_tokens_name_physical_domain_and_backend_incarnation.
// Two backends on one filesystem share a domain but not an incarnation, and
// one barrier satisfies a ticket from each. Macha's 100 ms window is stepped
// time here.
TEST(StoreStoragePool, TicketsNameThePhysicalDomainAndTheBackendIncarnation) {
  StoreBed bed;
  const auto disk_a = bed.dir.path() / "disk-a";
  const auto disk_b = bed.dir.path() / "disk-b";
  std::filesystem::create_directories(disk_a);
  std::filesystem::create_directories(disk_b);
  auto pool = bed.pool(bed.dir.path() / "state", {{disk_a, 64 * mib}, {disk_b, 64 * mib}}, 100ms, NodeId::random(), bed.time);
  ASSERT_TRUE(wait_until([&] { return pool->online_backends() == 2; }));

  std::optional<DurabilityTicket> first;
  std::optional<DurabilityTicket> second;
  for (uint8_t seed = 60; seed < 120 && !second; ++seed) {
    const auto bytes = pattern(128 * 1024, seed);
    const auto ticket = pool->put_deferred(object_id(bytes), bytes);
    ASSERT_TRUE(ticket.has_value());
    if (!first)
      first = ticket;
    else if (ticket->backend_instance != first->backend_instance)
      second = ticket;
  }
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  // Both configured paths are on the test directory's filesystem.
  EXPECT_EQ(first->domain, second->domain);
  EXPECT_NE(first->backend_instance, second->backend_instance);

  const auto barriers = pool->physical_barriers();
  auto a = std::async(std::launch::async, [&] { pool->durability_barrier(*first); });
  auto b = std::async(std::launch::async, [&] { pool->durability_barrier(*second); });
  const auto until = std::chrono::steady_clock::now() + 10s;
  while ((a.wait_for(1ms) != std::future_status::ready || b.wait_for(0ms) != std::future_status::ready) && std::chrono::steady_clock::now() < until) {
    bed.time.advance(100ms);
    pool->time_advanced();
  }
  ASSERT_TRUE(test::ready(a));
  ASSERT_TRUE(test::ready(b));
  a.get();
  b.get();
  EXPECT_EQ(pool->physical_barriers() - barriers, 1u);
  EXPECT_TRUE(pool->durability_covered(*first));
  EXPECT_TRUE(pool->durability_covered(*second));
}

// Requirement S15: a ticket satisfies nothing outside the process, domain and
// incarnation that issued it.
TEST(StoreStoragePool, ATicketFromAnotherProcessOrIncarnationSatisfiesNothing) {
  StoreBed bed;
  const auto disk = bed.dir.path() / "disk";
  std::filesystem::create_directories(disk);
  auto pool = bed.pool(bed.dir.path() / "state", {{disk, 64 * mib}});
  const auto bytes = pattern(64 * 1024, 7);
  const auto ticket = pool->put_deferred(object_id(bytes), bytes);
  ASSERT_TRUE(ticket.has_value());
  pool->durability_barrier(*ticket, DurabilityUrgency::immediate);
  EXPECT_TRUE(pool->durability_covered(*ticket));

  auto foreign = *ticket;
  foreign.epoch = NodeId::random();
  EXPECT_FALSE(pool->durability_covered(foreign));
  EXPECT_THROW(pool->durability_barrier(foreign), StaleDurabilityTicket);
  EXPECT_THROW(pool->durability_barrier(DurabilityTicket{}), std::invalid_argument);

  // The disk goes and comes back: a new incarnation, so the old ticket names
  // nothing, and the object is reasserted under a fresh one.
  std::filesystem::rename(disk, bed.dir.path() / "disk.away");
  pool->refresh();
  std::filesystem::rename(bed.dir.path() / "disk.away", disk);
  pool->refresh();
  ASSERT_EQ(pool->online_backends(), 1u);
  EXPECT_FALSE(pool->durability_covered(*ticket));
  EXPECT_THROW(pool->durability_barrier(*ticket), StaleDurabilityTicket);
  ASSERT_TRUE(wait_until([&] { return pool->has(object_id(bytes)); }));
  const auto reasserted = pool->reassert_durable(object_id(bytes));
  ASSERT_TRUE(reasserted.has_value());
  EXPECT_NE(reasserted->backend_instance, ticket->backend_instance);
  EXPECT_TRUE(pool->durability_covered(*reasserted));
  EXPECT_FALSE(pool->reassert_durable(object_id(pattern(64, 1))).has_value());
}

// Healing never reports durable bytes that are not (the maintainer, 2026-11-14: "healing is
// better", with the Macha session's guards). Replay takes a pack record whose header
// decodes without reading its payload, so after a power cut a header can be present
// with its payload lost: the re-derivation reads the copy back and finds nothing.
TEST(StoreStoragePool, ATornPayloadBehindAnIntactHeaderIsNotReasserted) {
  StoreBed bed;
  const auto disk = bed.dir.path() / "disk";
  const auto state = bed.dir.path() / "state";
  std::filesystem::create_directories(disk);
  StoragePoolOptions options;
  options.backends = {{disk, 64 * mib}};
  options.ledger_key = bed.node_local;
  const auto node = NodeId::random();
  const auto bytes = pattern(64 * 1024, 11);
  const auto id = object_id(bytes);
  std::optional<DurabilityTicket> ticket;
  {
    StoragePool pool(state, node, NodeId::random(), options, bed.key, bed.pool_services());
    ticket = pool.put_deferred(id, bytes);
    ASSERT_TRUE(ticket.has_value());
    pool.durability_barrier(*ticket, DurabilityUrgency::immediate);
  }
  std::filesystem::path pack;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(disk))
    if (entry.path().extension() == ".pack") pack = entry.path();
  ASSERT_FALSE(pack.empty());
  {
    // The header kept, the payload behind it never written.
    std::fstream file(pack, std::ios::in | std::ios::out | std::ios::binary);
    file.seekp(static_cast<std::streamoff>(local_format::pack_header_size));
    const std::string zeros(bytes.size(), '\0');
    file.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
    ASSERT_TRUE(file.good());
  }
  StoragePool pool(state, node, NodeId::random(), options, bed.key, bed.pool_services());
  ASSERT_EQ(pool.online_backends(), 1u);
  ASSERT_TRUE(wait_until([&] { return pool.has(id); }));
  EXPECT_FALSE(pool.reassert_durable(id, ticket).has_value());
}

// After a failed sync the failed pages stay cached and clean until a reboot, so a copy
// written past the failure reads back though the disk may not hold it, and a reopened
// backend's domain has no latch. The failure is kept under the state directory: what
// was durable before it is re-derived, what was not never is, after a reopen or a
// restart.
TEST(StoreStoragePool, ALatchedFailureIsNotReassertedAfterAReopenOrARestart) {
  StoreBed bed;
  const auto disk = bed.dir.path() / "disk";
  const auto away = bed.dir.path() / "disk.away";
  const auto state = bed.dir.path() / "state";
  std::filesystem::create_directories(disk);
  auto failing = std::make_shared<std::atomic<bool>>(false);
  StoragePoolOptions options;
  options.backends = {{disk, 64 * mib}};
  options.ledger_key = bed.node_local;
  options.before_sync = [failing] {
    if (failing->load()) throw std::runtime_error("injected sync failure");
  };
  const auto node = NodeId::random();
  const auto good = pattern(64 * 1024, 12);
  const auto lost = pattern(64 * 1024, 13);
  std::optional<DurabilityTicket> good_ticket;
  std::optional<DurabilityTicket> lost_ticket;
  {
    StoragePool pool(state, node, NodeId::random(), options, bed.key, bed.pool_services());
    good_ticket = pool.put_deferred(object_id(good), good);
    ASSERT_TRUE(good_ticket.has_value());
    pool.durability_barrier(*good_ticket, DurabilityUrgency::immediate);
    lost_ticket = pool.put_deferred(object_id(lost), lost);
    ASSERT_TRUE(lost_ticket.has_value());
    failing->store(true);
    EXPECT_ANY_THROW(pool.durability_barrier(*lost_ticket, DurabilityUrgency::immediate));
    failing->store(false);
    EXPECT_TRUE(std::filesystem::exists(state / durability_failures_name));

    // Reopened in the same process: a new incarnation on a new domain.
    std::filesystem::rename(disk, away);
    pool.refresh();
    std::filesystem::rename(away, disk);
    pool.refresh();
    ASSERT_EQ(pool.online_backends(), 1u);
    ASSERT_TRUE(wait_until([&] { return pool.has(object_id(lost)); }));
    EXPECT_FALSE(pool.reassert_durable(object_id(lost), lost_ticket).has_value());
    EXPECT_TRUE(pool.reassert_durable(object_id(good), good_ticket).has_value());
  }
  // Restarted without a reboot: another process, the failure read back from the state.
  StoragePool pool(state, node, NodeId::random(), options, bed.key, bed.pool_services());
  ASSERT_EQ(pool.online_backends(), 1u);
  ASSERT_TRUE(wait_until([&] { return pool.has(object_id(lost)); }));
  EXPECT_FALSE(pool.reassert_durable(object_id(lost), lost_ticket).has_value());
  EXPECT_TRUE(pool.reassert_durable(object_id(good), good_ticket).has_value());
}

// Requirement L21 and the seam step 2's claims attach to: a claimed copy is
// never swept, however old and long unreferenced; the claim is asked again
// just before the delete; and an unreferenced object goes only once this
// node has seen it so for the grace, on its own clock.
TEST(StoreStoragePool, AClaimedCopyIsUntouchable) {
  StoreBed bed;
  const auto disk = bed.dir.path() / "disk";
  std::filesystem::create_directories(disk);
  auto pool = bed.pool(bed.dir.path() / "state", {{disk, 64 * mib}});
  const auto claimed_bytes = pattern(32 * 1024, 1);
  const auto late_bytes = pattern(32 * 1024, 2);
  const auto free_bytes = pattern(32 * 1024, 3);
  const auto claimed = object_id(claimed_bytes);
  const auto late = object_id(late_bytes);
  const auto unclaimed = object_id(free_bytes);
  for (const auto* bytes : {&claimed_bytes, &late_bytes, &free_bytes}) ASSERT_TRUE(pool->put(object_id(*bytes), *bytes));
  for (const auto& id : {claimed, late, unclaimed})
    std::filesystem::last_write_time(object_path(disk, id), std::filesystem::file_time_type::clock::now() - 48h);

  // `late` is unclaimed when the first sweep looks and when the second
  // decides, and claimed by the time the second would delete it.
  std::map<ObjectId, int> asked;
  const StoragePool::ClaimCheck claim = [&](const ObjectId& id) { return id == claimed || (id == late && ++asked[id] > 2); };
  ledger::UnreferencedSince sightings(bed.dir.path() / "state" / "retention" / "unreferenced-data.bin", bed.node_local,
                                      dannan::status::ScopedLogger(bed.sink, "sightings"), bed.ports.files());
  const std::vector<ObjectId> none;
  const auto sweep = [&](uint64_t now) {
    StoragePool::MaintenanceResult total;
    for (int slice = 0; slice < 64; ++slice) {
      const auto step = pool->gc_step(none, none, 24h, 16, {}, claim, &sightings, now, 30 * 24h);
      total.bytes += step.bytes;
      total.deferred = total.deferred || step.deferred;
      if (step.complete) break;
    }
    return total;
  };
  const uint64_t day0 = 1'000'000'000'000;
  // First sighting: nothing has been unreferenced here for the grace.
  const auto first = sweep(day0);
  EXPECT_TRUE(first.deferred);
  EXPECT_EQ(first.bytes, 0u);
  EXPECT_TRUE(pool->has(unclaimed));
  // A claimed object is never sighted at all.
  EXPECT_EQ(sightings.size(), 2u);

  const auto later = sweep(day0 + static_cast<uint64_t>(std::chrono::milliseconds(31 * 24h).count()));
  EXPECT_GT(later.bytes, 0u);
  EXPECT_FALSE(pool->has(unclaimed));
  EXPECT_TRUE(pool->has(claimed));
  EXPECT_TRUE(pool->has(late));
  EXPECT_EQ(asked[late], 3);
}

// The slice that completes a sweep says whether anything in the whole pass was
// put off, not only in that slice. Macha's gc_step (98b816d, storage_pool.cpp:
// 1030-1083) says only the slice's, so when a pass's deferrals all fell in
// earlier slices its loop waits for an event (maintenance.cpp:1077-1089) with
// unripe objects on disk: the seed 102 stress failure. The maintainer chose to fix it here
// (2026-11-09), so Macha's loop, unchanged, waits for the grace instead.
TEST(StoreStoragePool, TheSliceThatCompletesASweepReportsEveryDeferralInItsPass) {
  StoreBed bed;
  const auto disk = bed.dir.path() / "disk";
  std::filesystem::create_directories(disk);
  auto pool = bed.pool(bed.dir.path() / "state", {{disk, 64 * mib}});
  std::vector<ObjectId> ids;
  for (uint8_t seed = 1; seed <= 3; ++seed) {
    const auto bytes = pattern(32 * 1024, seed);
    ASSERT_TRUE(pool->put(object_id(bytes), bytes));
    ids.push_back(object_id(bytes));
    std::filesystem::last_write_time(object_path(disk, object_id(bytes)), std::filesystem::file_time_type::clock::now() - 48h);
  }
  ledger::UnreferencedSince sightings(bed.dir.path() / "state" / "retention" / "unreferenced-data.bin", bed.node_local,
                                      dannan::status::ScopedLogger(bed.sink, "sightings"), bed.ports.files());
  const std::vector<ObjectId> none;
  const uint64_t day0 = 1'000'000'000'000;
  const auto pass = [&](uint64_t now, size_t& deferred_slices) {
    StoragePool::MaintenanceResult last;
    for (int slice = 0; slice < 16; ++slice) {
      last = pool->gc_step(none, none, 24h, 1, {}, {}, &sightings, now, 30 * 24h);
      if (last.complete) break;
      if (last.deferred) ++deferred_slices;
    }
    return last;
  };
  size_t deferred_slices = 0;
  const auto first = pass(day0, deferred_slices);
  ASSERT_TRUE(first.complete);
  EXPECT_EQ(deferred_slices, 3u);
  EXPECT_TRUE(first.deferred);
  EXPECT_EQ(sightings.size(), 3u);

  // Ripe a month on: everything goes, nothing is put off, and the pass says so.
  deferred_slices = 0;
  const auto ripe = pass(day0 + static_cast<uint64_t>(std::chrono::milliseconds(31 * 24h).count()), deferred_slices);
  ASSERT_TRUE(ripe.complete);
  EXPECT_EQ(deferred_slices, 0u);
  EXPECT_FALSE(ripe.deferred);
  for (const auto& id : ids) EXPECT_FALSE(pool->has(id));
}

// Macha (tests/test_presence.cpp): test_a_backend_offline_and_readopted_leaves_presence_exact.
TEST(StoreStoragePool, ABackendOfflineAndReadoptedLeavesPresenceExact) {
  StoreBed bed;
  const auto backend = bed.dir.path() / "data";
  std::filesystem::create_directories(backend);
  auto pool = bed.pool(bed.dir.path() / "pool-state", {{backend, 64ULL << 20}});
  ASSERT_TRUE(wait_until([&] { return pool->online_backends() == 1; }, 5s));
  const auto bytes = numbered(1);
  const auto id = object_id(bytes);
  ASSERT_TRUE(pool->put(id, bytes));
  const auto absent = object_id(numbered(2));
  EXPECT_TRUE(pool->has(id));

  auto away = backend;
  away += ".away";
  std::filesystem::rename(backend, away);
  pool->refresh();
  ASSERT_EQ(pool->online_backends(), 0u);
  EXPECT_FALSE(pool->has(id));
  EXPECT_FALSE(pool->has(absent));

  std::filesystem::rename(away, backend);
  pool->refresh();
  ASSERT_EQ(pool->online_backends(), 1u);
  ASSERT_TRUE(wait_until([&] { return pool->has(id); }, 5s));
  EXPECT_FALSE(pool->has(absent));
}

// Macha (tests/test_presence.cpp): test_the_held_identity_names_exactly_what_the_pool_holds.
// The identity moves with every put, removal and disk, comes back to the
// same value for the same holdings, and its removals never return to where
// they were. A view stays as it was taken.
TEST(StoreStoragePool, TheHeldIdentityNamesExactlyWhatThePoolHolds) {
  StoreBed bed;
  const auto backend = bed.dir.path() / "data";
  std::filesystem::create_directories(backend);
  auto pool = bed.pool(bed.dir.path() / "pool-state", {{backend, 64ULL << 20}});
  ASSERT_TRUE(wait_until([&] { return pool->online_backends() == 1; }, 5s));
  ASSERT_TRUE(wait_until([&] { return pool->held_view().identity.complete; }, 10s));
  const auto empty = pool->held_view();

  const auto first = numbered(1);
  const auto second = numbered(2);
  const auto absent = object_id(numbered(3));
  ASSERT_TRUE(pool->put(object_id(first), first));
  const auto one = pool->held_view();
  EXPECT_TRUE(one.identity.complete);
  EXPECT_NE(one.identity.hash, empty.identity.hash);
  EXPECT_EQ(one.identity.removals, empty.identity.removals);
  EXPECT_TRUE(one.held(object_id(first)));
  EXPECT_FALSE(one.held(absent));

  ASSERT_TRUE(pool->put(object_id(second), second));
  const auto two = pool->held_view();
  EXPECT_NE(two.identity.hash, one.identity.hash);
  EXPECT_TRUE(two.held(object_id(second)));
  EXPECT_FALSE(one.held(object_id(second)));

  // The same ids, the same identity; the removal is counted.
  ASSERT_TRUE(pool->remove(object_id(second)));
  const auto removed = pool->held_view();
  EXPECT_EQ(removed.identity.hash, one.identity.hash);
  EXPECT_GT(removed.identity.removals, one.identity.removals);
  EXPECT_FALSE(removed.held(object_id(second)));
  EXPECT_TRUE(two.held(object_id(second)));

  // The disk goes: nothing held, and its going counts as a removal.
  auto away = backend;
  away += ".away";
  std::filesystem::rename(backend, away);
  pool->refresh();
  ASSERT_EQ(pool->online_backends(), 0u);
  const auto gone = pool->held_view();
  EXPECT_TRUE(gone.identity.complete);
  EXPECT_NE(gone.identity.hash, removed.identity.hash);
  EXPECT_GT(gone.identity.removals, removed.identity.removals);
  EXPECT_FALSE(gone.held(object_id(first)));

  // It comes back holding what it held: the same identity, and the removals
  // never back where they were.
  std::filesystem::rename(away, backend);
  pool->refresh();
  ASSERT_EQ(pool->online_backends(), 1u);
  ASSERT_TRUE(wait_until([&] { return pool->held_view().identity.complete; }, 10s));
  const auto back = pool->held_view();
  EXPECT_EQ(back.identity.hash, removed.identity.hash);
  EXPECT_GE(back.identity.removals, gone.identity.removals);
  EXPECT_TRUE(back.held(object_id(first)));
}

// Macha (tests/test_presence.cpp): test_the_held_identity_is_the_same_on_any_number_of_disks.
// A pool holding ids across two disks names them as a pool holding the same
// ids on one disk does.
TEST(StoreStoragePool, TheHeldIdentityIsTheSameOnAnyNumberOfDisks) {
  StoreBed bed;
  const auto a = bed.dir.path() / "a";
  const auto b = bed.dir.path() / "b";
  const auto single = bed.dir.path() / "single";
  for (const auto& path : {a, b, single}) std::filesystem::create_directories(path);
  auto two = bed.pool(bed.dir.path() / "two-state", {{a, 64ULL << 20}, {b, 64ULL << 20}});
  auto one = bed.pool(bed.dir.path() / "one-state", {{single, 64ULL << 20}});
  ASSERT_TRUE(wait_until([&] { return two->online_backends() == 2; }, 5s));
  ASSERT_TRUE(wait_until([&] { return one->online_backends() == 1; }, 5s));
  ASSERT_TRUE(wait_until([&] { return two->held_view().identity.complete; }, 10s));
  ASSERT_TRUE(wait_until([&] { return one->held_view().identity.complete; }, 10s));
  for (uint64_t n = 0; n < 300; ++n) {
    const auto bytes = numbered(n);
    ASSERT_TRUE(two->put(object_id(bytes), bytes));
    ASSERT_TRUE(one->put(object_id(bytes), bytes));
  }
  const auto many = two->held_view();
  const auto lone = one->held_view();
  EXPECT_EQ(many.trie->parts().size(), 2u);
  EXPECT_GT(many.trie->parts()[0].size(), 0u);
  EXPECT_GT(many.trie->parts()[1].size(), 0u);
  EXPECT_EQ(many.identity.hash, lone.identity.hash);
  EXPECT_EQ(many.trie->root(), lone.trie->root());
}

// Macha (tests/test_baselines.cpp): test_baseline_data_store_has. A timing,
// printed as Macha's BENCH line; it asserts only that has() did its work.
TEST(StoreStoragePool, DataStoreHasBaseline) {
  constexpr size_t object_count = 2000;
  StoreBed bed;
  const auto backend = bed.dir.path() / "data";
  std::filesystem::create_directories(backend);
  auto pool = bed.pool(bed.dir.path() / "pool-state", {{backend, 1ULL << 30}});
  ASSERT_TRUE(wait_until([&] { return pool->online_backends() == 1; }));
  std::vector<ObjectId> present;
  std::vector<ObjectId> absent;
  for (size_t i = 0; i < object_count; ++i) {
    const auto bytes = numbered(i);
    const auto id = object_id(bytes);
    ASSERT_TRUE(pool->put(id, bytes));
    present.push_back(id);
    absent.push_back(object_id(numbered(i + object_count)));
  }
  const auto report = [](std::string_view name, std::chrono::steady_clock::duration elapsed, uint64_t ops) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    std::cout << "BENCH name=" << name << " ns_per_op=" << (ops ? ns / static_cast<int64_t>(ops) : 0) << " ops=" << ops << '\n';
  };

  constexpr int rounds = 20;
  size_t found = 0;
  auto started = std::chrono::steady_clock::now();
  for (int round = 0; round < rounds; ++round)
    for (const auto& id : present) found += pool->has(id) ? 1 : 0;
  report("data_store.has.present", std::chrono::steady_clock::now() - started, rounds * object_count);
  EXPECT_EQ(found, rounds * object_count);

  size_t missing = 0;
  started = std::chrono::steady_clock::now();
  for (int round = 0; round < rounds; ++round)
    for (const auto& id : absent) missing += pool->has(id) ? 0 : 1;
  report("data_store.has.absent", std::chrono::steady_clock::now() - started, rounds * object_count);
  EXPECT_EQ(missing, rounds * object_count);
}

// A read that fails on the device says nothing about the object, so neither a
// read nor the scrub deletes it (the maintainer, 2026-11-05). Only bytes that were read and
// do not open are removed. A directory where the file was makes read(2) fail.
TEST(StoreStoragePool, AReadErrorKeepsTheObject) {
  StoreBed bed;
  const auto state = bed.dir.path() / "state";
  const auto disk = bed.dir.path() / "disk";
  std::filesystem::create_directories(disk);
  auto pool = bed.pool(state, {{disk, 64 * mib}}, 500ms, NodeId::random());
  ASSERT_EQ(pool->online_backends(), 1u);
  const auto data = pattern(2 * mib);
  const auto id = object_id(data);
  ASSERT_TRUE(pool->put(id, data));
  const auto file = test::object_path(disk, id);
  ASSERT_TRUE(std::filesystem::is_regular_file(file));
  const auto aside = bed.dir.path() / "aside";
  std::filesystem::rename(file, aside);
  std::filesystem::create_directory(file);
  const auto failures = [&] { return bed.observations.counter("storage.read_failures").load(); };
  const auto before = failures();
  EXPECT_FALSE(pool->get(id).has_value());
  EXPECT_TRUE(pool->has(id));
  EXPECT_EQ(failures(), before + 1);
  for (int slices = 0; slices < 8; ++slices)
    if (pool->scrub_step(0, 16).complete) break;
  EXPECT_TRUE(pool->has(id));
  EXPECT_TRUE(std::filesystem::is_directory(file));
  std::filesystem::remove(file);
  std::filesystem::rename(aside, file);
  EXPECT_EQ(pool->get(id), std::optional<Bytes>(data));
  // Bytes that read and do not open still go, and are no read failure: by a reader,
  // and by the scrub (Macha's test_a_failed_read_keeps_the_object_and_a_bad_record_is_
  // removed, its other half).
  corrupt_object(disk, id);
  const auto before_corrupt = failures();
  EXPECT_FALSE(pool->get(id).has_value());
  EXPECT_FALSE(pool->has(id));
  EXPECT_EQ(failures(), before_corrupt);
  const auto other = pattern(64 * 1024, 5);
  const auto other_id = object_id(other);
  ASSERT_TRUE(pool->put(other_id, other));
  corrupt_object(disk, other_id);
  bool complete = false;
  for (int slices = 0; slices < 16 && !complete; ++slices) complete = pool->scrub_step(0, 16).complete;
  ASSERT_TRUE(complete);
  EXPECT_FALSE(pool->has(other_id));
}

// What a holder says of a copy it sends: the classes recorded, and where there is no record, its
// stored kind's until a class was ever named here, and unknown from then, a restart included.
TEST(StoreStoragePool, ACopySentSaysItsClasses) {
  using ledger::HeldClasses;
  using ledger::PutClasses;
  StoreBed bed;
  const auto state = bed.dir.path() / "state";
  const auto disk = bed.dir.path() / "disk";
  std::filesystem::create_directories(disk);
  const auto node = NodeId::random();
  const auto plain = pattern(4096, 1);
  const auto classed = pattern(4097, 2);
  const auto unrecorded = object_id(pattern(4098, 3));
  const HeldClasses stored_kind{.unknown = false, .stored_kind = true, .names = {}};
  const HeldClasses not_known{.unknown = true, .stored_kind = false, .names = {}};
  const auto says = [](const StoragePool& pool, const ObjectId& id, const HeldClasses& classes) {
    const auto out = pool.copy_classes(id);
    return out.said == PutClasses::Said::holder && out.classes == classes;
  };
  {
    auto pool = bed.pool(state, {{disk, 64 * mib}}, 500ms, node);
    ASSERT_TRUE(test::wait_until([&] { return pool->held_view().identity.complete; }));
    ASSERT_TRUE(pool->put(object_id(plain), plain, PutClasses::written("")));
    EXPECT_TRUE(says(*pool, object_id(plain), stored_kind));
    EXPECT_TRUE(says(*pool, unrecorded, stored_kind));
    ASSERT_TRUE(pool->put(object_id(classed), classed, PutClasses::written("one")));
    EXPECT_TRUE(says(*pool, object_id(classed), {.unknown = false, .stored_kind = false, .names = {"one"}}));
    EXPECT_TRUE(says(*pool, object_id(plain), stored_kind));
    EXPECT_TRUE(says(*pool, unrecorded, not_known));
  }
  auto pool = bed.pool(state, {{disk, 64 * mib}}, 500ms, node);
  EXPECT_TRUE(says(*pool, object_id(classed), {.unknown = false, .stored_kind = false, .names = {"one"}}));
  EXPECT_TRUE(says(*pool, unrecorded, not_known));
}

}  // namespace
// Two disks hold one object, each under its own class: the node holds it under both, and says so to
// a peer that asks its held trie. What another holder says is recorded on each of the disks that
// hold the object, once, and says nothing of an object no disk holds.
TEST(StoreStoragePool, EveryDiskThatHoldsAnObjectLearnsItsClasses) {
  using ledger::HeldClasses;
  using ledger::HeldLedger;
  using ledger::ObjectClasses;
  using ledger::PutClasses;
  StoreBed bed;
  const auto state = bed.dir.path() / "state";
  const auto first = bed.dir.path() / "first";
  const auto second = bed.dir.path() / "second";
  std::filesystem::create_directories(first);
  std::filesystem::create_directories(second);
  const auto node = NodeId::random();
  const auto data = pattern(4096, 1);
  const auto id = object_id(data);
  const auto elsewhere = object_id(pattern(4097, 2));
  const auto of = [](std::set<std::string> names) { return HeldClasses{.unknown = false, .stored_kind = false, .names = std::move(names)}; };
  const auto seeded = [](const StoragePool& pool) { return test::wait_until([&] { return pool.held_view().identity.complete; }); };
  for (const auto& [disk, name] : {std::pair{first, "one"}, std::pair{second, "two"}}) {
    auto pool = bed.pool(state, {{disk, 64 * mib}}, 500ms, node);
    ASSERT_TRUE(seeded(*pool));
    ASSERT_TRUE(pool->put(id, data, PutClasses::written(name)));
  }
  {
    auto pool = bed.pool(state, {{first, 64 * mib}, {second, 64 * mib}}, 500ms, node);
    ASSERT_EQ(pool->online_backends(), 2u);
    ASSERT_TRUE(seeded(*pool));
    EXPECT_EQ(pool->classes(id), std::optional(of({"one", "two"})));
    EXPECT_EQ(pool->held_view().trie->get(id), std::optional(HeldLedger::value_of(of({"one", "two"}))));

    const std::vector<ObjectClasses> learnt{{id, of({"three"})}, {elsewhere, of({"three"})}};
    pool->learn_classes(learnt);
    const auto after = pool->held_view();
    EXPECT_EQ(after.trie->get(id), std::optional(HeldLedger::value_of(of({"one", "three", "two"}))));
    EXPECT_FALSE(pool->has(elsewhere));
    EXPECT_FALSE(after.held(elsewhere));
    pool->learn_classes(learnt);
    EXPECT_EQ(pool->held_view().identity.hash, after.identity.hash);
    EXPECT_EQ(pool->held_view().identity.removals, after.identity.removals);
  }
  for (const auto& [disk, name] : {std::pair{first, "one"}, std::pair{second, "two"}}) {
    SCOPED_TRACE(name);
    auto pool = bed.pool(state, {{disk, 64 * mib}}, 500ms, node);
    ASSERT_TRUE(seeded(*pool));
    EXPECT_EQ(pool->classes(id), std::optional(of({name, "three"})));
  }
}

}  // namespace dagda::store
