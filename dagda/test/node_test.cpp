//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Step 7a: dagda::Node, the assembly every cluster test now opens through
// the fixture. From the design (TODO/ACTIVE.md step 7a; requirements C4, C5;
// the maintainer, 2026-11-04 night: a node that finds a v18 disk refuses to start and
// names dagda-migrate): the order it opens and stops in, its refusals, the
// storage lock on every root against a second node and the migration, the
// message types it registers, its Status figures and readiness.

#include "dagda/node.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <boost/asio/thread_pool.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "dagda/agree/durable_store.h"
#include "dagda/migrate/migrate.h"
#include "dagda/store/messages.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/legacy_v18.h"
#include "dannan/agree/agreement.h"
#include "dannan/agree/memory_store.h"
#include "dannan/supervise/startup.h"
#include "dannan/test/fixtures/gate.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda {
namespace {

using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using namespace std::chrono_literals;

// The stages a node reports, in order.
struct Stages {
  std::mutex mutex;
  std::vector<std::string> seen;
  std::function<void(std::string_view)> sink() {
    return [this](std::string_view what) {
      std::lock_guard lock(mutex);
      seen.emplace_back(what);
    };
  }
  std::vector<std::string> take() {
    std::lock_guard lock(mutex);
    return std::exchange(seen, {});
  }
};

const std::vector<std::string> opens{"open message-types", "open state-layout", "open node-local-key", "open storage-pool",     "open admission",
                                     "open control-store", "open cache",        "open claims",         "open reference-counts", "open distributed-store",
                                     "open heads",         "open availability", "open repair",         "open storage-server",   "open maintenance"};
// Step 7b: the maintenance thread stops first. Admission is opened and not listed here: it
// refuses from the start of the stop, but stays until the node is destroyed, because a host
// may still hold a DataAdmission that gives back into it.
const std::vector<std::string> stops{"stop maintenance",          "stop space-founding", "stop storage-server", "stop repair",
                                     "stop control-availability", "stop availability",   "stop heads",          "stop distributed-store",
                                     "stop reference-counts",     "stop claims",         "stop cache",          "stop control-store",
                                     "stop storage-pool",         "stop wrap-keys",      "stop node-local-key", "stop state-layout"};

std::string refusal_of(ClusterNode& node) {
  try {
    node.start();
  } catch (const NodeRefused& refused) {
    return refused.what();
  }
  ADD_FAILURE() << node.name() << " was not refused";
  return {};
}

// The DATA pool and the control chain recover side by side, as Macha's do
// (local_state.cpp:57-79 at f0597a4): a pool held in its stage leaves the control
// store and the cache to come up and be reported ready, and the open waits for both.
// Macha's stage names are heard on the thread that does the plane: data-storage on
// the pool's, control-storage, cache and retention on the open's (the store map,
// pool gap 1).
TEST(Node, TheDataPoolAndTheControlChainRecoverSideBySide) {
  dannan::test::Gate gate;
  Cluster cluster;
  dannan::test::GateOpener opener(gate);
  struct Heard {
    std::mutex mutex;
    std::vector<std::string> stages;
  };
  auto heard = std::make_shared<Heard>();
  ClusterNodeOptions options;
  options.startup_stage = [&gate, heard](std::string_view stage) {
    {
      std::lock_guard lock(heard->mutex);
      heard->stages.emplace_back(stage);
    }
    if (stage == "data-storage") gate.enter_and_wait();
  };
  auto& a = cluster.add("a", options);
  auto opening = std::async(std::launch::async, [&] { a.open(); });
  ASSERT_TRUE(gate.wait_for_entries(1, 10s));
  EXPECT_TRUE(test::wait_until([&] { return a.context().readiness().has("control_storage") && a.context().readiness().has("cache"); }))
      << "the control chain waited for the pool";
  EXPECT_FALSE(a.context().readiness().has("data_storage"));
  EXPECT_EQ(opening.wait_for(0ms), std::future_status::timeout);
  gate.open();
  ASSERT_EQ(opening.wait_for(30s), std::future_status::ready);
  opening.get();
  EXPECT_TRUE(a.context().readiness().has("data_storage"));
  EXPECT_TRUE(a.context().readiness().has("retention"));
  std::lock_guard lock(heard->mutex);
  for (const auto* stage : {"data-storage", "control-storage", "cache", "retention"})
    EXPECT_NE(std::find(heard->stages.begin(), heard->stages.end(), stage), heard->stages.end()) << stage;
}

// It opens in the design's order on a fresh state and again on the state it
// left, stops in the reverse order, and what it held is still held.
TEST(Node, OpensAndStopsInOrderOnAFreshStateAndAReopenedOne) {
  Cluster cluster;
  Stages stages;
  ClusterNodeOptions options;
  options.trace = stages.sink();
  auto& a = cluster.add("a", options);
  a.start();
  EXPECT_EQ(stages.take(), opens);
  // Macha's journal at a start (local_state.cpp:102-119, retention.cpp:398 at 98b816d);
  // Dagda's own steps below it, at debug.
  using dannan::status::LogLevel;
  EXPECT_TRUE(test::saw(a.log(), LogLevel::info,
                        "data io pressure gate enabled expected_ms=25+120/MiB slowdown_percent=300 release_percent=150 outlier_percent=1000 min_background=1"));
  EXPECT_TRUE(test::saw(a.log(), LogLevel::info, "node data storage ready used=0 capacity="));
  EXPECT_TRUE(test::saw(a.log(), LogLevel::info, "retention claims moved into the ledger data=0 control=0"));
  EXPECT_FALSE(test::saw(a.log(), LogLevel::info, "open storage-pool"));
  EXPECT_TRUE(test::saw(a.log(), LogLevel::debug, "open storage-pool"));
  EXPECT_FALSE(test::saw(a.log(), LogLevel::info, "node open: "));
  const auto data = test::numbered(7);
  const auto id = store::object_id(data);
  store::WriteOptions write;
  write.ack_level = store::Durability::persisted;
  ASSERT_TRUE(a.store().write(id, data, write).met);
  a.stop();
  EXPECT_EQ(stages.take(), stops);
  a.start();
  EXPECT_EQ(stages.take(), opens);
  EXPECT_TRUE(a.store().has(id));
  a.stop();
  EXPECT_EQ(stages.take(), stops);
}

// The state a released Dagda left opens here with what it held, and from then on says what an
// older Dagda refuses: before this node's first claim that names a space, not at some later one.
TEST(Node, AStateOfTheReleasedLayoutOpensAndIsNoLongerTheOlderStores) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  const auto data = test::numbered(7);
  const auto id = store::object_id(data);
  store::WriteOptions write;
  write.ack_level = store::Durability::persisted;
  ASSERT_TRUE(a.store().write(id, data, write).met);
  a.stop();
  const auto marker = a.state() / "storage-layout";
  const auto said = [&] {
    std::ifstream in(marker);
    std::string line;
    std::getline(in, line);
    return line;
  };
  const auto domain = said().substr(said().find(' '));
  std::ofstream(marker, std::ios::trunc) << "dagda-state-layout-v19" << domain << "\n";
  a.start();
  EXPECT_EQ(said(), "dagda-state-layout-v20" + domain);
  EXPECT_TRUE(a.store().has(id));
  a.stop();
}

// A v18 state, and a v18 backend under a v19 state, are refused with the
// migration's command and the state path; nothing on either disk changes.
TEST(Node, AV18DiskIsRefusedNamingTheMigrationAndNothingChanges) {
  Cluster cluster;
  auto& a = cluster.add("a");
  test::legacy::write_state_layout_v18(a.state());
  test::legacy::write_backend_marker_v18(a.state(), a.backend(), dannan::identity::NodeId::random(), dannan::identity::NodeId::random());
  const auto state_before = test::legacy::tree_digest(a.state());
  const auto backend_before = test::legacy::tree_digest(a.backend());
  auto why = refusal_of(a);
  EXPECT_NE(why.find("dagda-migrate --state " + a.state().string()), std::string::npos) << why;
  EXPECT_FALSE(a.running());
  // Its v18 DATA disk is refused first: Macha's data storage line (local_state.cpp:127).
  EXPECT_TRUE(test::saw(a.log(), dannan::status::LogLevel::error, "node data storage recovery failed: "));
  EXPECT_EQ(test::legacy::tree_digest(a.state()), state_before);
  EXPECT_EQ(test::legacy::tree_digest(a.backend()), backend_before);

  // A v19 node whose backend is put back as Macha left it.
  auto& b = cluster.add("b");
  b.start();
  b.stop();
  test::legacy::write_backend_marker_v18(b.state(), b.backend(), b.id(), dannan::identity::NodeId::random(), false);
  const auto b_before = test::legacy::tree_digest(b.state());
  why = refusal_of(b);
  EXPECT_NE(why.find("backend " + b.backend().string()), std::string::npos) << why;
  // Refused as the DATA pool opens: Macha's data storage line (local_state.cpp:127).
  EXPECT_TRUE(test::saw(b.log(), dannan::status::LogLevel::error, "node data storage recovery failed: "));
  EXPECT_NE(why.find("dagda-migrate"), std::string::npos) << why;
  EXPECT_EQ(test::legacy::tree_digest(b.state()), b_before);
}

// Macha's metadata not yet moved to its head space (a v19 state between the
// migration's stages, or one whose --heads never ran): a node running head
// spaces is refused naming the metadata pass, rather than starting its spaces
// empty beside it (the Macha session, 2026-11-10, as the maintainer's ruling for a v18
// disk), and nothing changes. The cache's old seed alone refuses too. With
// heads off, Macha's own replica still runs on it and the node opens.
TEST(Node, MachasUnmovedMetadataRefusesAHeadsNodeNamingTheMigration) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  a.stop();
  std::filesystem::create_directories(a.state() / "metadata");
  std::ofstream(a.state() / "metadata" / "history.log") << "Macha's";
  const auto before = test::legacy::tree_digest(a.state());
  auto why = refusal_of(a);
  EXPECT_NE(why.find("dagda-migrate --heads --state " + a.state().string()), std::string::npos) << why;
  EXPECT_FALSE(a.running());
  EXPECT_EQ(test::legacy::tree_digest(a.state()), before);

  a.options().heads = false;
  a.start();
  EXPECT_TRUE(a.running());
  a.stop();

  auto& b = cluster.add("b");
  b.options().cache.path = cluster.dir() / "b-cache";
  b.start();
  b.stop();
  std::filesystem::create_directories(cluster.dir() / "b-cache" / "metadata");
  std::ofstream(cluster.dir() / "b-cache" / "metadata" / "current.meta") << "Macha's seed";
  why = refusal_of(b);
  EXPECT_NE(why.find("dagda-migrate --heads --state " + b.state().string()), std::string::npos) << why;
  EXPECT_NE(why.find("current.meta"), std::string::npos) << why;
  EXPECT_FALSE(b.running());
}

// A plane that fails is marked on the node's readiness at once, from its own thread, as
// Macha's LocalState marked it (local_state.cpp:127, :183 at 98b816d), while the other
// plane is still held: the node says failed, and why, before the other plane ends. Found
// by Macha's port (service_root's failed-startup cases, 2026-11-17): the failure was told
// only when both planes had ended. Both ways: the DATA pool fails on its thread while
// the control chain is held, and the cache fails on the opening thread while the pool is
// held, its reason empty.
TEST(Node, APlaneThatFailsIsMarkedFailedWhileTheOtherIsStillRecovering) {
  struct Shape {
    std::string failing;
    std::string held;
    std::string why;
    std::string line;
  };
  for (const auto& shape : {Shape{"data-storage", "control-storage", "backend missing", "node data storage recovery failed: backend missing"},
                            Shape{"cache", "data-storage", "", "node local state recovery failed: "}}) {
    dannan::test::Gate gate;
    Cluster cluster;
    ClusterNodeOptions options;
    options.startup_stage = [&gate, shape](std::string_view stage) {
      if (stage == shape.held) gate.enter_and_wait();
      if (stage == shape.failing) throw std::runtime_error(shape.why);
    };
    auto& a = cluster.add("a", options);
    dannan::test::GateOpener opener(gate);
    auto starting = std::async(std::launch::async, [&] {
      try {
        a.start();
      } catch (const std::exception&) {
      }
    });
    dannan::test::GateOpener release(gate);
    ASSERT_TRUE(gate.wait_for_entries(1, 10s)) << shape.failing;
    EXPECT_TRUE(test::wait_until([&] { return a.context().readiness().failed(); }, 5s)) << shape.failing << " failed with " << shape.held << " still held";
    EXPECT_TRUE(test::saw(a.log(), dannan::status::LogLevel::error, shape.line)) << shape.failing;
    gate.open();
    ASSERT_EQ(starting.wait_for(30s), std::future_status::ready);
    EXPECT_FALSE(a.running());
  }
}

// A stop while the store opens on the owner's thread waits for the open, which ends
// refused, and leaves nothing running: an owner stopping its node while its recovery
// thread is still opening must not tear the parts down under the open. Found by Macha's
// port, whose test fixture did that and crashed in the open (2026-11-17, its fixture
// since fixed); Dagda guards it rather than leave every host to order it.
TEST(Node, AStopWhileTheStoreOpensWaitsForTheOpenWhichEndsRefused) {
  dannan::test::Gate gate;
  Cluster cluster;
  ClusterNodeOptions options;
  options.open_later = true;
  options.startup_stage = [&gate](std::string_view stage) {
    if (stage == "control-storage") gate.enter_and_wait();
  };
  auto& a = cluster.add("a", options);
  a.start();
  dannan::test::GateOpener opener(gate);
  auto opening = std::async(std::launch::async, [&] {
    try {
      a.dagda_node().open_store();
      return std::string("opened");
    } catch (const NodeRefused& refused) {
      return std::string("refused: ") + refused.what();
    }
  });
  dannan::test::GateOpener release(gate);
  ASSERT_TRUE(gate.wait_for_entries(1, 10s));
  auto stopping = std::async(std::launch::async, [&] { a.dagda_node().stop(); });
  EXPECT_EQ(stopping.wait_for(500ms), std::future_status::timeout) << "the stop did not wait for the open";
  gate.open();
  ASSERT_EQ(opening.wait_for(30s), std::future_status::ready);
  ASSERT_EQ(stopping.wait_for(30s), std::future_status::ready);
  const auto opened = opening.get();
  EXPECT_EQ(opened.find("refused: "), 0u) << opened;
  EXPECT_FALSE(a.dagda_node().running());
}

// No custody, no node-local key: the ledgers would have no key, so the
// node is refused and says why.
TEST(Node, ANodeWithoutCustodyIsRefused) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.custody = false;
  auto& a = cluster.add("a", options);
  const auto why = refusal_of(a);
  EXPECT_NE(why.find("no key custody"), std::string::npos) << why;
  EXPECT_FALSE(a.running());
  // Refused before any disk: Macha's local state line (local_state.cpp:183 at 98b816d).
  EXPECT_TRUE(test::saw(a.log(), dannan::status::LogLevel::error, "node local state recovery failed: "));
}

// The storage lock on the state and every root: a second node on the same
// state, or on the same backend, is refused while the first runs, and so is
// the migration given a running node's backend; a root the migration holds
// refuses the node. The first node runs on throughout.
TEST(Node, TheStorageLockRefusesASecondNodeAndTheMigration) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();

  ClusterNodeOptions same_state;
  same_state.state = a.state();
  same_state.hosts_extents = false;
  auto& b = cluster.add("b", same_state);
  auto why = refusal_of(b);
  EXPECT_NE(why.find(a.state().string() + " is in use"), std::string::npos) << why;

  ClusterNodeOptions same_backend;
  same_backend.data = a.backend();
  auto& c = cluster.add("c", same_backend);
  why = refusal_of(c);
  EXPECT_NE(why.find(a.backend().string() + " is in use"), std::string::npos) << why;

  // The migration's library entry, given a v18 state and the running node's
  // backend: refused at the backend's lock, before any key or write.
  const auto scratch = cluster.dir() / "migration";
  test::legacy::write_state_layout_v18(scratch / "state");
  const auto& suite = cluster.crypto().dannan();
  auto& files = cluster.ports().files();
  (void)dannan::identity::KeyCustody::create(files, scratch / "custody", Cluster::custody_source(), suite);
  const auto custody = dannan::identity::KeyCustody::open(files, scratch / "custody", Cluster::custody_source(), suite);
  const auto node_local = std::make_shared<const domain::StorageKey>(domain::StorageKey::derive_node_local(custody, suite.kdf_v1));
  const auto backend_before = test::legacy::tree_digest(a.backend());
  try {
    migrate::MigrationOptions migration;
    migration.files = &files;
    (void)migrate::migrate_state(scratch / "state", {a.backend()}, test::known_answer_key(), node_local, migration);
    ADD_FAILURE() << "the migration ran under a running node";
  } catch (const migrate::MigrationRefused& refused) {
    why = refused.what();
    EXPECT_NE(why.find(a.backend().string() + " is in use (is the node running?)"), std::string::npos) << why;
  }
  EXPECT_EQ(test::legacy::tree_digest(a.backend()), backend_before);

  const auto data = test::numbered(11);
  store::WriteOptions write;
  write.ack_level = store::Durability::persisted;
  EXPECT_TRUE(a.store().write(store::object_id(data), data, write).met);

  // The other way: the migration holds the backend (as it does while it
  // runs), and the node is refused.
  a.stop();
  {
    store::StorageLock held(a.backend(), files);
    why = refusal_of(a);
    EXPECT_NE(why.find(a.backend().string() + " is in use"), std::string::npos) << why;
  }
  a.start();
  EXPECT_TRUE(a.store().has(store::object_id(data)));
}

// The node registers Dagda's types before the Dannan node starts (C5): a
// second registration clashes, so a second store on the same Dannan node is
// refused, and a store opened after the Dannan node started is refused too.
TEST(Node, RegistersDagdasMessageTypesBeforeTheDannanNodeStarts) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.open();
  EXPECT_THROW(store::message::register_types(a.context().routes()), std::invalid_argument);
  ClusterNodeOptions other;
  other.state = cluster.dir() / "other-state";
  other.hosts_extents = false;
  auto& b = cluster.add("b", other);
  const auto second_store = [&] {
    try {
      Node second(a.context(), cluster.crypto().suite, test::known_answer_key(), b.node_options());
      ADD_FAILURE() << "a second store opened on one Dannan node";
    } catch (const NodeRefused& refused) {
      return std::string(refused.what());
    }
    return std::string();
  };
  auto why = second_store();
  EXPECT_NE(why.find("registered already"), std::string::npos) << why;
  a.node().start();
  why = second_store();
  EXPECT_NE(why.find("before the Dannan node starts"), std::string::npos) << why;
  a.stop();
}

uint64_t figure(const dannan::status::Surface::Snapshot& snapshot, const std::string& name) {
  const auto found = snapshot.values.find(name);
  if (found == snapshot.values.end()) {
    ADD_FAILURE() << name << " not published";
    return 0;
  }
  const auto* value = std::get_if<uint64_t>(&found->second);
  if (!value) {
    ADD_FAILURE() << name << " is not a count";
    return 0;
  }
  return *value;
}

// The store's figures are in Dannan's Status surface under "dagda.", and the
// node's readiness planes are ready once it has opened (C4).
TEST(Node, PublishesTheStoresFiguresAndGoesReady) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  auto& readiness = a.context().readiness();
  for (const auto* plane : {"data_storage", "control_storage", "cache", "retention", "metadata"}) EXPECT_TRUE(readiness.has(plane)) << plane;
  EXPECT_TRUE(readiness.complete());
  EXPECT_FALSE(readiness.failed());

  auto snapshot = a.context().status().snapshot();
  EXPECT_EQ(figure(snapshot, "dagda.context_version"), context_version);
  EXPECT_EQ(figure(snapshot, "dagda.storage.limit"), 64ULL * 1024 * 1024);
  EXPECT_EQ(figure(snapshot, "dagda.storage.backends_online"), 1u);
  EXPECT_EQ(figure(snapshot, "dagda.storage.used"), 0u);
  EXPECT_EQ(std::get<bool>(snapshot.values.at("dagda.storage.degraded")), false);
  EXPECT_EQ(std::get<bool>(snapshot.values.at("dagda.cache.enabled")), false);
  EXPECT_EQ(std::get<std::string>(snapshot.values.at("dagda.domain.name")), "macha");
  EXPECT_EQ(std::get<std::string>(snapshot.values.at("dagda.repair.gate.last")), "none");
  EXPECT_EQ(figure(snapshot, "dagda.repair.passes"), 0u);
  EXPECT_TRUE(snapshot.values.contains("dagda.admission.credit_used"));

  const auto data = test::numbered(3);
  store::WriteOptions write;
  write.ack_level = store::Durability::persisted;
  ASSERT_TRUE(a.store().write(store::object_id(data), data, write).met);
  a.dagda_node().publish_status();
  snapshot = a.context().status().snapshot();
  EXPECT_GT(figure(snapshot, "dagda.storage.used"), 0u);
  a.stop();
}

// The node declares its own readiness planes (Dannan 0.4.1's
// Readiness::declare), so an owner names none of Dagda's in its
// NodeConfig: the node still reports each and goes ready.
TEST(Node, DeclaresItsOwnReadinessPlanes) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  auto& readiness = a.context().readiness();
  for (const auto* plane : {"data_storage", "control_storage", "cache", "retention", "metadata"}) EXPECT_TRUE(readiness.has(plane)) << plane;
  EXPECT_TRUE(readiness.complete());
  EXPECT_FALSE(readiness.failed());
  a.stop();
}

// A node that opens with every backend offline is ready but degraded, and says
// so: it must not crash-loop on a startup timeout (the maintainer, 2026-11-05). A backend
// coming online clears it.
TEST(Node, NoBackendOnlineIsReadyButDegraded) {
  Cluster cluster;
  const auto bad = cluster.dir() / "bad";
  std::filesystem::create_directories(bad);
  std::ofstream(bad / store::backend_marker_name) << "not a marker\n";
  ClusterNodeOptions options;
  options.data = bad;
  auto& a = cluster.add("a", options);
  a.start();
  auto& node = a.dagda_node();
  const auto degraded = [&] {
    node.publish_status();
    return std::get<bool>(a.context().status().snapshot().values.at("dagda.storage.degraded"));
  };
  EXPECT_TRUE(a.data().degraded());
  EXPECT_TRUE(degraded());
  // Macha's words (local_state.cpp:121 at 98b816d).
  EXPECT_TRUE(test::saw(a.log(), dannan::status::LogLevel::warn, "node data storage degraded: no disk online of 1; running without one until it returns"));
  EXPECT_TRUE(a.context().readiness().complete());
  auto backends = node.options().pool.backends;
  // A disk mounted there: a path that is not a directory stays offline (Macha's
  // activate, storage_pool.cpp:175-178 at f0597a4).
  std::filesystem::create_directories(cluster.dir() / "good");
  backends[0].path = cluster.dir() / "good";
  node.reconfigure({backends, {}});
  EXPECT_FALSE(degraded());
  EXPECT_TRUE(a.context().readiness().complete());
  a.stop();
}

// A backend path that does not exist is a disk not mounted: it stays offline and
// nothing is made there, so no write lands on the filesystem beneath the mount point
// (Macha's activate, storage_pool.cpp:175-178 at f0597a4). Before, the node's lock on
// the root made the directory and the pool adopted it as an empty disk (the store map,
// pool and local store, gap 2).
TEST(Node, AMissingBackendPathStaysOfflineAndIsNotCreated) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.data = cluster.dir() / "unmounted";
  options.create_backends = false;
  auto& a = cluster.add("a", options);
  a.start();
  EXPECT_TRUE(a.data().degraded());
  EXPECT_FALSE(std::filesystem::exists(cluster.dir() / "unmounted"));
  a.data().refresh();
  EXPECT_FALSE(std::filesystem::exists(cluster.dir() / "unmounted"));
  a.stop();
}

// Mounted later, the disk comes online at the next refresh, and this node holds its
// lock from then on: another process is refused it.
TEST(Node, ABackendThatAppearsLaterComesOnlineHeldByThisNode) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.data = cluster.dir() / "later";
  options.create_backends = false;
  auto& a = cluster.add("a", options);
  a.start();
  ASSERT_TRUE(a.data().degraded());
  std::filesystem::create_directories(cluster.dir() / "later");
  a.data().refresh();
  EXPECT_FALSE(a.data().degraded());
  EXPECT_THROW(store::StorageLock held(cluster.dir() / "later", cluster.ports().files()), std::runtime_error);
  a.stop();
}

// What the operator sees of one configured DATA disk, by its place in the configuration.
struct DiskShown {
  std::string path;
  std::string state;
  std::string why;
  uint64_t since_unix_ms = 0;
};

// Nothing when the node says nothing about that disk.
std::optional<DiskShown> disk_shown(ClusterNode& node, size_t place) {
  node.dagda_node().publish_status();
  const auto snapshot = node.context().status().snapshot();
  const auto name = "dagda.storage.disk." + std::to_string(place);
  for (const auto* field : {".path", ".state", ".why", ".since_unix_ms"})
    if (!snapshot.values.contains(name + field)) return std::nullopt;
  return DiskShown{std::get<std::string>(snapshot.values.at(name + ".path")), std::get<std::string>(snapshot.values.at(name + ".state")),
                   std::get<std::string>(snapshot.values.at(name + ".why")), figure(snapshot, name + ".since_unix_ms")};
}

std::string data_health_reason(ClusterNode& node) {
  for (const auto& state : node.context().readiness().checks())
    if (state.name == "dagda.data") return state.reason;
  return {};
}

store::WriteEvidence durable_write(ClusterNode& node, unsigned seed) {
  const auto data = test::numbered(seed);
  store::WriteOptions write;
  write.ack_level = store::Durability::durable;
  write.deadline = 10s;
  return node.store().write(store::object_id(data), data, write);
}

// The refusal of a durable write by a node none of whose disks is there: it says so, and
// never that the store is full.
void expect_refused_for_no_disk(ClusterNode& node, unsigned seed) {
  const auto evidence = durable_write(node, seed);
  EXPECT_FALSE(evidence.met);
  EXPECT_EQ(evidence.holders(), 0u);
  const auto* here = evidence.on(node.id());
  ASSERT_NE(here, nullptr);
  EXPECT_EQ(here->state, store::ReplicaState::refused);
  EXPECT_NE(here->why.find("storage_unavailable"), std::string::npos) << here->why;
  EXPECT_EQ(here->why.find("storage_full"), std::string::npos) << here->why;
}

// A DATA folder that is not there (the coordinator's ruling, 2026-12-27): the node runs, never
// makes the folder, logs it as an error, and shows the operator which folder, why, and since
// when, the time standing still while nothing changes.
TEST(Node, AMissingDataFolderIsShownToTheOperatorAsAnErrorWithSinceWhen) {
  Cluster cluster;
  const auto folder = cluster.dir() / "unmounted";
  ClusterNodeOptions options;
  options.data = folder;
  options.create_backends = false;
  auto& a = cluster.add("a", options);
  const auto before = cluster.ports().wall().unix_ms();
  a.start();
  const auto after = cluster.ports().wall().unix_ms();
  EXPECT_TRUE(a.running());
  EXPECT_TRUE(test::saw(a.log(), dannan::status::LogLevel::error, folder.string()));
  EXPECT_NE(data_health_reason(a).find(folder.string()), std::string::npos) << data_health_reason(a);

  const auto shown = disk_shown(a, 0);
  ASSERT_TRUE(shown.has_value()) << "the status says nothing of the disk";
  EXPECT_EQ(shown->path, folder.string());
  EXPECT_EQ(shown->state, "offline");
  EXPECT_FALSE(shown->why.empty());
  EXPECT_GE(shown->since_unix_ms, before);
  EXPECT_LE(shown->since_unix_ms, after);
  a.data().refresh();
  const auto again = disk_shown(a, 0);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again->since_unix_ms, shown->since_unix_ms);
  EXPECT_FALSE(std::filesystem::exists(folder));
  a.stop();
}

// One disk of two missing: the node stores on the other, and names the one that is not there.
TEST(Node, OneMissingDataFolderOfTwoIsNamedAndTheOtherTakesThePuts) {
  Cluster cluster;
  const auto missing = cluster.dir() / "unmounted";
  ClusterNodeOptions options;
  options.create_backends = false;
  options.more_backends = {missing};
  auto& a = cluster.add("a", options);
  std::filesystem::create_directories(a.backend());
  a.start();
  EXPECT_TRUE(durable_write(a, 1).met);
  EXPECT_FALSE(std::filesystem::exists(missing));
  EXPECT_NE(data_health_reason(a).find(missing.string()), std::string::npos) << data_health_reason(a);
  const auto there = disk_shown(a, 0);
  const auto gone = disk_shown(a, 1);
  ASSERT_TRUE(there.has_value() && gone.has_value()) << "the status says nothing of the disks";
  EXPECT_EQ(there->state, "online");
  EXPECT_EQ(gone->state, "offline");
  EXPECT_EQ(gone->path, missing.string());
  a.stop();
}

// Each durable put on a node with no DATA folder is refused by that name.
TEST(Node, ADurablePutWithNoDataFolderIsRefusedByName) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.data = cluster.dir() / "unmounted";
  options.create_backends = false;
  auto& a = cluster.add("a", options);
  a.start();
  for (unsigned seed = 1; seed <= 3; ++seed) expect_refused_for_no_disk(a, seed);
  EXPECT_FALSE(std::filesystem::exists(cluster.dir() / "unmounted"));
  a.stop();
}

// A folder that appears while the node runs, as a disk mounted late, is taken up by the node
// itself: no restart, and nothing asks it to look.
TEST(Node, ADataFolderThatAppearsLaterIsTakenUpWithNoRestart) {
  Cluster cluster;
  const auto folder = cluster.dir() / "later";
  ClusterNodeOptions options;
  options.data = folder;
  options.create_backends = false;
  auto& a = cluster.add("a", options);
  a.start();
  expect_refused_for_no_disk(a, 1);
  std::filesystem::create_directories(folder);
  ASSERT_TRUE(test::wait_until([&] { return !a.data().degraded(); })) << "the node never looked again";
  EXPECT_TRUE(durable_write(a, 1).met);
  const auto shown = disk_shown(a, 0);
  ASSERT_TRUE(shown.has_value()) << "the status says nothing of the disk";
  EXPECT_EQ(shown->state, "online");
  EXPECT_TRUE(shown->why.empty()) << shown->why;
  a.stop();
}

// A disk that left a running node is refused and shown as one never there, and taken up again
// with what it held.
TEST(Node, ADataFolderThatLeavesIsRefusedByTheSameNameAndTakenUpAgain) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  ASSERT_TRUE(durable_write(a, 1).met);
  const auto away = cluster.dir() / "away";
  std::filesystem::rename(a.backend(), away);
  ASSERT_TRUE(test::wait_until([&] { return a.data().degraded(); }));
  expect_refused_for_no_disk(a, 2);
  EXPECT_FALSE(std::filesystem::exists(a.backend()));
  const auto gone = disk_shown(a, 0);
  std::filesystem::rename(away, a.backend());
  ASSERT_TRUE(test::wait_until([&] { return !a.data().degraded(); }));
  EXPECT_TRUE(a.data().has(store::object_id(test::numbered(1))));
  EXPECT_TRUE(durable_write(a, 2).met);
  ASSERT_TRUE(gone.has_value()) << "the status says nothing of the disk";
  EXPECT_EQ(gone->state, "offline");
  EXPECT_EQ(gone->path, a.backend().string());
  a.stop();
}

// The store's health is Dannan's readiness check "dagda.data", pushed as the pool changes
// (the special-roles audit, item 4): not_ready while no DATA backend is online, ready once one
// comes online, with no poll in between. A durability check stands beside it, ready.
TEST(Node, TheStoresHealthIsADannanReadinessCheckPushedAsThePoolChanges) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.data = cluster.dir() / "later";
  options.create_backends = false;
  auto& a = cluster.add("a", options);
  a.start();
  const auto check = [&](const std::string& name) -> std::optional<dannan::status::CheckState> {
    for (auto& state : a.context().readiness().checks())
      if (state.name == name) return state;
    return std::nullopt;
  };
  ASSERT_TRUE(check("dagda.data"));
  EXPECT_EQ(check("dagda.data")->health, dannan::status::Health::not_ready);
  EXPECT_NE(check("dagda.data")->reason.find("no DATA backend is online"), std::string::npos) << check("dagda.data")->reason;
  ASSERT_TRUE(check("dagda.durability"));
  EXPECT_EQ(check("dagda.durability")->health, dannan::status::Health::ready);
  ASSERT_TRUE(check("dagda.control"));
  EXPECT_EQ(check("dagda.control")->health, dannan::status::Health::ready);
  EXPECT_EQ(a.context().readiness().health(), dannan::status::Health::not_ready);

  std::filesystem::create_directories(cluster.dir() / "later");
  a.data().refresh();
  EXPECT_TRUE(test::wait_until([&] { return check("dagda.data") && check("dagda.data")->health == dannan::status::Health::ready; }));
  a.stop();
}

// A path that cannot be made (beneath a file) is a disk not there either: the node
// runs, degraded, rather than being refused (the store map, pool and local store, gap 2).
TEST(Node, ABackendPathThatCannotBeCreatedLeavesTheNodeDegradedNotRefused) {
  Cluster cluster;
  std::ofstream(cluster.dir() / "a-file") << "not a directory\n";
  ClusterNodeOptions options;
  options.data = cluster.dir() / "a-file" / "data";
  options.create_backends = false;
  auto& a = cluster.add("a", options);
  a.start();
  EXPECT_TRUE(a.running());
  EXPECT_TRUE(a.data().degraded());
  a.stop();
}

// A cache that cannot be had (its path beneath a file, or another holding it) is a cache
// turned off, not a node refused: Macha's cache warns "persistent cache disabled: " and
// the node runs without it (persistent_cache.cpp:73-84 at f0597a4; the store map's
// review, the cache root).
TEST(Node, ACacheThatCannotBeHadIsDisabledAndTheNodeRuns) {
  Cluster cluster;
  std::ofstream(cluster.dir() / "a-file") << "not a directory\n";
  ClusterNodeOptions beneath_a_file;
  beneath_a_file.cache.path = cluster.dir() / "a-file" / "cache";
  beneath_a_file.cache.max_blocks = 64;
  auto& a = cluster.add("a", beneath_a_file);
  a.start();
  EXPECT_TRUE(a.running());
  EXPECT_FALSE(a.cache().enabled());
  EXPECT_TRUE(test::saw(a.log(), dannan::status::LogLevel::warn, "persistent cache disabled: "));
  a.stop();

  const auto held_path = cluster.dir() / "held-cache";
  std::filesystem::create_directories(held_path);
  store::StorageLock held(held_path, cluster.ports().files());
  ClusterNodeOptions held_elsewhere;
  held_elsewhere.cache.path = held_path;
  held_elsewhere.cache.max_blocks = 64;
  auto& b = cluster.add("b", held_elsewhere);
  b.start();
  EXPECT_TRUE(b.running());
  EXPECT_FALSE(b.cache().enabled());
  b.stop();
}

// Macha's node answers while its store recovers: the Dannan node starts first, so
// Status and its roster work and the store's planes read as not ready, then the
// store opens with the node already running.
TEST(Node, OpensInTwoPartsWithTheDannanNodeAlreadyRunning) {
  Cluster cluster;
  auto& peer = cluster.add("peer");
  ClusterNodeOptions options;
  options.open_later = true;
  auto& late = cluster.add("late", options);
  cluster.start_all();
  EXPECT_FALSE(late.dagda_node().running());
  EXPECT_FALSE(late.context().readiness().has("data_storage"));
  EXPECT_FALSE(late.context().readiness().complete());
  EXPECT_TRUE(test::wait_until([&] { return late.context().nodes().active().size() == 2u; }));

  late.dagda_node().open_store();
  EXPECT_TRUE(late.dagda_node().running());
  EXPECT_TRUE(late.context().readiness().has("data_storage"));
  EXPECT_TRUE(late.context().readiness().complete());
  EXPECT_THROW(late.dagda_node().open_store(), std::logic_error);
  ASSERT_TRUE(cluster.converged());
  const auto bytes = test::pattern(4096, 61);
  EXPECT_TRUE(peer.store().put(store::object_id(bytes), bytes));
  EXPECT_TRUE(late.store().get(store::object_id(bytes)).has_value());
}

// A store that cannot open is refused at open_store, the node stays up to say why,
// and stopping it is safe. Stopping one that never opened is too.
TEST(Node, ALateOpenCanBeRefusedOrNeverHappen) {
  Cluster cluster;
  ClusterNodeOptions never;
  never.open_later = true;
  auto& a = cluster.add("never", never);
  a.start();
  EXPECT_FALSE(a.dagda_node().running());
  a.stop();

  ClusterNodeOptions refused;
  refused.open_later = true;
  auto& b = cluster.add("refused", refused);
  b.start();
  // Another process holds the state.
  {
    store::StorageLock held(b.state(), cluster.ports().files());
    EXPECT_THROW(b.dagda_node().open_store(), NodeRefused);
  }
  EXPECT_TRUE(b.context().readiness().failed());
  EXPECT_FALSE(b.dagda_node().running());
  b.stop();
}

// Macha (tests/test_storage_v18.cpp): test_unversioned_state_is_refused, over a
// whole node. A state holding files and no marker is refused, saying a store
// begins only in an empty directory, and left as it was. A DATA backend holding an
// old layout's files leaves the node up with nothing online: ready but degraded
// (the maintainer, 2026-11-05).
TEST(Node, AnUnversionedStateIsRefusedAndAnUnversionedBackendIsReadyButDegraded) {
  Cluster cluster;
  auto& old_state = cluster.add("old-state");
  std::filesystem::create_directories(old_state.state());
  std::ofstream(old_state.state() / "metadata.bin") << "old namespace";
  const auto why = refusal_of(old_state);
  EXPECT_NE(why.find("no storage-layout marker"), std::string::npos) << why;
  EXPECT_NE(why.find("begins only in an empty state directory"), std::string::npos) << why;
  EXPECT_FALSE(old_state.running());
  EXPECT_FALSE(std::filesystem::exists(old_state.state() / "storage-layout"));

  auto& boundary = cluster.add("fresh-boundary");
  std::filesystem::create_directories(boundary.backend() / "objects");
  std::ofstream(boundary.backend() / "objects" / "legacy") << "old namespace";
  boundary.start();
  EXPECT_TRUE(boundary.context().readiness().control_plane_online());
  EXPECT_TRUE(boundary.data().degraded());
  EXPECT_TRUE(boundary.context().readiness().complete());
  EXPECT_FALSE(boundary.context().readiness().failed());
  EXPECT_EQ(boundary.data().online_backends(), 0u);
  EXPECT_EQ(boundary.data().limit(), 0u);
  boundary.stop();
}

// Macha (tests/test_root_parts.cpp):
// test_node_resources_yield_the_loader_to_a_recent_viewer_under_pressure. Law 3
// as the node wires it: under device pressure the loader yields only while a
// foreground user has been active within the quiet window, read from the node's
// activity clock on the node's time. Stopped, it admits nothing.
TEST(Node, TheLoaderYieldsToARecentForegroundUserUnderPressure) {
  using dannan::sched::FrameType;
  dannan::test::SteppedTime time;
  const store::DataWorkContext loader(FrameType::loader);
  std::optional<store::DataResourceArbiter::Lease> first;
  store::DataResourceArbiter* credit = nullptr;
  std::optional<bool> admitted_once_stopped;
  Cluster cluster;
  ClusterNodeOptions options;
  options.time = &time;
  options.background_concurrency = 8;
  options.repair.foreground_quiet = 2s;
  options.trace = [&](std::string_view stage) {
    // Admission stopped first, and the credit lives until after the server.
    if (stage != "stop storage-server" || !credit) return;
    first.reset();
    admitted_once_stopped = credit->try_acquire(loader, 4096).has_value();
  };
  auto& a = cluster.add("a", options);
  a.open();
  credit = a.credit();
  ASSERT_NE(credit, nullptr);

  a.data().service_monitor().note(2000ms, 4096);
  ASSERT_TRUE(a.data().service_monitor().pressured());

  // One loader lease is always admitted; the pressure gate judges the next.
  first = credit->try_acquire(loader, 4096);
  ASSERT_TRUE(first.has_value());

  // No foreground user: pressure alone does not hold an import back.
  EXPECT_TRUE(credit->try_acquire(loader, 4096).has_value());
  EXPECT_EQ(credit->stats().pressure_refusals, 0u);

  // A foreground read within the window: the loader is refused.
  a.dagda_node().activity().note(FrameType::foreground, 1);
  time.advance(1999ms);
  EXPECT_FALSE(credit->try_acquire(loader, 4096).has_value());
  EXPECT_EQ(credit->stats().pressure_refusals, 1u);

  // The window passes with no more activity: admitted again.
  time.advance(1ms);
  EXPECT_TRUE(credit->try_acquire(loader, 4096).has_value());
  EXPECT_EQ(credit->stats().pressure_refusals, 1u);

  a.stop();
  EXPECT_EQ(admitted_once_stopped, std::optional<bool>{false});
}

// Macha (tests/test_rpc_cluster.cpp): test_service_startup_gate_spares_progress_
// and_ends_a_stall, what the owner needs of Node::open (the Macha session's
// answers, 2026-11-05: StartupStageHook). The gate itself is the owner's, over
// dannan::supervise::StartupStallGate. A stage may hold the open; the owner's
// progress spares it through three windows while recovery ticks; silence for
// the window ends it; let go, the open goes on. A real open's recovery ticks the
// same progress.
TEST(Node, AStageHoldsTheOpenAndTheOwnersProgressTellsAStallFromRecovery) {
  dannan::test::SteppedTime time;
  dannan::test::Gate gate;
  dannan::supervise::StartupProgress progress;
  Cluster cluster;
  ClusterNodeOptions options;
  options.startup_progress = &progress;
  options.trace = [&](std::string_view stage) {
    if (stage == "open storage-pool") gate.enter_and_wait();
  };
  auto& a = cluster.add("a", options);

  dannan::supervise::StartupStallGate stall(400ms, 0ms, time.now(), progress.value());
  auto opening = std::async(std::launch::async, [&] { a.open(); });
  ASSERT_TRUE(gate.wait_for_entries(1, 10s));

  // Recovery ticks for three windows: the gate holds.
  for (int tick = 0; tick < 24; ++tick) {
    progress.note();
    time.advance(50ms);
    EXPECT_FALSE(stall.stalled(time.now(), progress.value()));
  }
  // Silence: the gate fires at the window and no sooner.
  EXPECT_FALSE(stall.stalled(time.now(), progress.value()));
  time.advance(399ms);
  EXPECT_FALSE(stall.stalled(time.now(), progress.value()));
  time.advance(1ms);
  EXPECT_TRUE(stall.stalled(time.now(), progress.value()));
  EXPECT_EQ(opening.wait_for(0ms), std::future_status::timeout);

  gate.open();
  ASSERT_EQ(opening.wait_for(30s), std::future_status::ready);
  opening.get();
  ASSERT_TRUE(a.running());

  const auto data = test::numbered(11);
  store::WriteOptions write;
  write.ack_level = store::Durability::persisted;
  ASSERT_TRUE(a.store().write(store::object_id(data), data, write).met);
  a.stop();
  // No clean checkpoint to trust: the open's accounting scan walks the store,
  // on its own thread.
  std::filesystem::remove(a.backend() / ".macha.accounting");
  const auto before = progress.value();
  a.open();
  EXPECT_TRUE(test::wait_until([&] { return progress.value() > before; }));
  a.stop();
}

// Macha has no device reserve; its facade turns Dagda's off, and DATA work then goes
// uncapped by it.
TEST(Node, TheDeviceReserveCanBeOff) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.device_reserve = false;
  auto& a = cluster.add("a", options);
  cluster.start_all();
  EXPECT_EQ(a.dagda_node().io(), nullptr);
  const auto bytes = test::pattern(4096, 91);
  EXPECT_TRUE(a.store().put(store::object_id(bytes), bytes));
  EXPECT_TRUE(a.store().get(store::object_id(bytes)).has_value());
  a.dagda_node().publish_status();
}

// The harness's two-machine workloads run one cluster in two processes: each a Cluster
// over a kept directory, the second given a copy of the first's CA and its node's
// endpoint as a seed. Shown here with two Clusters in one process. (Two with a CA each
// join as well, on the cluster key every fixture node keeps; one CA is kept so the
// certificates agree too, as in one process.)
TEST(DagdaNode, TwoKeptClustersWithOneCaAreOneCluster) {
  dannan::test::TempDir temp;
  Cluster first(temp.path() / "first", 1500ms);
  auto& a = first.add("a");
  a.start();
  std::filesystem::create_directories(temp.path() / "second");
  for (const auto* file : {"ca.key", "ca.pem"}) std::filesystem::copy_file(temp.path() / "first" / file, temp.path() / "second" / file);
  Cluster second(temp.path() / "second", 1500ms);
  ClusterNodeOptions joining;
  joining.seeds = {{a.host(), a.port()}};
  auto& b = second.add("b", joining);
  b.start();
  const auto sees = [](ClusterNode& observer, ClusterNode& other) {
    return test::wait_until([&] {
      for (const auto& record : observer.context().nodes().active())
        if (record.id == other.id()) return true;
      return false;
    });
  };
  EXPECT_TRUE(sees(a, b));
  EXPECT_TRUE(sees(b, a));
}

// A node listens where it is told: the port given, not a free one.
TEST(DagdaNode, ANodeTakesThePortItIsGiven) {
  Cluster cluster;
  ClusterNodeOptions fixed;
  fixed.port = dannan::test::free_port();
  auto& node = cluster.add("node", fixed);
  EXPECT_EQ(node.port(), fixed.port);
  node.start();
  EXPECT_EQ(node.context().identity().id(), node.id());
}

// A hosted system's Agreement on the fixture's nodes (Manannan's ask, 2026-12-14): with no genesis,
// as Dannan's default, no slot has members and the space cannot be founded; with
// Cluster::found_agreement() every node is genesis, the ids made before the start being the ones
// the nodes start with, and the space is founded across the cluster.
std::optional<dannan::agree::Outcome> found_space(Cluster& cluster, ClusterNode& by) {
  const std::string space = "fixture";
  for (auto& node : cluster.nodes()) {
    node->context().agreement().serve(space, space, std::make_shared<dannan::agree::MemoryStore>(cluster.io().context.get_executor(), true));
    node->context().nodes().advertise(space, {});
  }
  if (!cluster.converged()) return std::nullopt;
  const auto founded = std::make_shared<std::promise<dannan::agree::Outcome>>();
  auto future = founded->get_future();
  by.context().agreement().found(space, 5000ms, cluster.io().context.get_executor(),
                                 [founded](dannan::agree::Outcome outcome) { founded->set_value(outcome); });
  if (future.wait_for(10s) != std::future_status::ready) return std::nullopt;
  return future.get();
}

TEST(DagdaNode, AnAgreementSpaceIsFoundedOnlyOnAClusterWithAGenesis) {
  Cluster without;
  without.add("a");
  auto& b = without.add("b");
  without.start_all();
  const auto refused = found_space(without, b);
  ASSERT_TRUE(refused.has_value());
  EXPECT_FALSE(refused->committed);

  Cluster with;
  auto& c = with.add("c");
  auto& d = with.add("d");
  const auto made = c.founding_id();
  with.found_agreement();
  EXPECT_EQ(d.options().agreement_genesis, (std::vector{made, d.founding_id()}));
  with.start_all();
  EXPECT_EQ(c.id(), made);
  const auto founded = found_space(with, d);
  ASSERT_TRUE(founded.has_value());
  EXPECT_TRUE(founded->committed) << founded->why;
}

// Founding a space kept on disk, through the node (TODO/2026-12-25-founding-a-durable-space.md). Every
// Dagda node answers for itself, one that does not serve the space among them, or a member with
// nothing to say would hold the act as one that is down does. Until the act is run the status says
// what the space waits for.
TEST(DagdaNode, ASpaceKeptOnDiskIsFoundedThroughAnyNodeAndTheStatusSaysWhatItWaitsFor) {
  using agree::FoundingMember;
  using agree::FoundingReport;
  const std::string space = "fixture";
  // Outlives the nodes, whose agreements hold the stores.
  boost::asio::thread_pool disk(1);
  Cluster cluster;
  ClusterNodeOptions options;
  options.founding = {.settle = 200ms, .ask = 5000ms, .look_every = 100ms};
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.found_agreement();
  auto& bystander = cluster.add("bystander", options);
  bystander.options().agreement_genesis = a.options().agreement_genesis;
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  std::vector<std::shared_ptr<agree::DurableStore>> stores;
  for (auto* node : {&a, &b}) {
    auto& context = node->context();
    stores.push_back(std::make_shared<agree::DurableStore>(agree::DurableStore::Parts{
        cluster.ports().files(), node->state() / "agree" / space, std::make_shared<const domain::StorageKey>(node->node_local_key()), domain::domain_v1, space,
        disk.get_executor(), context.time().executor(), context.logger("agree"), cluster.crypto().dannan()}));
    context.agreement().serve(space, space, stores.back());
    context.nodes().advertise(space, {});
    node->dagda_node().space_founding().serve(space, stores.back());
  }
  const auto figure = [&](const std::string& name) -> std::string {
    a.dagda_node().publish_status();
    const auto values = a.context().status().snapshot().values;
    const auto found = values.find("dagda.agree." + space + "." + name);
    return found == values.end() ? "" : std::get<std::string>(found->second);
  };
  EXPECT_TRUE(test::wait_until([&] { return figure("state") == "unfounded"; }, 10s)) << "the status says " << figure("state");
  EXPECT_NE(figure("why").find("SpaceFounding::found"), std::string::npos) << figure("why");
  EXPECT_FALSE(stores[0]->ready() || stores[1]->ready());

  const auto told = std::make_shared<std::promise<FoundingReport>>();
  auto future = told->get_future();
  bystander.dagda_node().space_founding().found(space, 15000ms, cluster.io().context.get_executor(),
                                                [told](FoundingReport report) { told->set_value(std::move(report)); });
  ASSERT_EQ(future.wait_for(30s), std::future_status::ready);
  const auto report = future.get();
  EXPECT_EQ(report.result, FoundingReport::Result::founded) << report.why;
  EXPECT_EQ(report.members.size(), 3u);
  for (const auto& member : report.members)
    EXPECT_EQ(member.state, member.node == bystander.id() ? FoundingMember::State::not_serving : FoundingMember::State::opened) << member.why;
  EXPECT_TRUE(stores[0]->ready() && stores[1]->ready());
  EXPECT_EQ(figure("state"), "working");
  EXPECT_EQ(figure("why"), "");

  a.dagda_node().space_founding().unserve(space);
  EXPECT_EQ(figure("state"), "") << "a space no longer served is still reported";
}

// A cluster of one whose space was in use before founding was an act of its own, started again on
// the same disk: it has no other node to ask, and needs neither the act nor a recovery.
TEST(DagdaNode, AClusterOfOneUpgradedInPlaceKeepsItsSpaceWithNoAct) {
  using dannan::agree::Outcome;
  const std::string space = "fixture";
  const dannan::agree::Name name{'o', 'w', 'n', 'e', 'r'};
  const dannan::agree::Bytes value{'o', 'n', 'e'};
  boost::asio::thread_pool disk(1);
  Cluster cluster;
  ClusterNodeOptions options;
  options.founding = {.settle = 200ms, .ask = 5000ms, .look_every = 100ms};
  auto& node = cluster.add("node", options);
  cluster.found_agreement();
  cluster.start_all();

  const auto open = [&](bool fresh) {
    auto& context = node.context();
    agree::DurableStoreOptions store_options;
    store_options.fresh = fresh;
    return std::make_shared<agree::DurableStore>(
        agree::DurableStore::Parts{cluster.ports().files(), node.state() / "agree" / space, std::make_shared<const domain::StorageKey>(node.node_local_key()),
                                   domain::domain_v1, space, disk.get_executor(), context.time().executor(), context.logger("agree"),
                                   cluster.crypto().dannan()},
        agree::DurableStore::Codec{}, store_options);
  };
  const auto ended = [&](auto start) -> std::optional<Outcome> {
    const auto told = std::make_shared<std::promise<Outcome>>();
    auto future = told->get_future();
    start([told](Outcome outcome) { told->set_value(std::move(outcome)); });
    if (future.wait_for(20s) != std::future_status::ready) return std::nullopt;
    return future.get();
  };

  // As it ran before: served by the Agreement alone, its store made fresh.
  auto store = open(true);
  node.context().agreement().serve(space, space, store);
  node.context().nodes().advertise(space, {});
  const auto slot = dannan::agree::slot_of(name, node.context().agreement().table().slots);
  const auto written = ended([&](auto done) {
    const auto change = [value](std::span<const std::optional<dannan::agree::Bytes>>) {
      dannan::agree::Changed out;
      out.values = {value};
      return out;
    };
    node.context().agreement().change(space, slot, {name}, {node.id()}, 0, change, {}, 10000ms, cluster.io().context.get_executor(), done);
  });
  ASSERT_TRUE(written.has_value());
  ASSERT_TRUE(written->committed) << written->why;

  node.stop();
  store.reset();
  node.start();
  store = open(false);
  EXPECT_TRUE(store->ready());
  node.context().agreement().serve(space, space, store);
  node.context().nodes().advertise(space, {});
  node.dagda_node().space_founding().serve(space, store);

  const auto read =
      ended([&](auto done) { node.context().agreement().read(space, slot, {name}, {node.id()}, 0, {}, 10000ms, cluster.io().context.get_executor(), done); });
  ASSERT_TRUE(read.has_value());
  ASSERT_TRUE(read->committed) << read->why;
  ASSERT_EQ(read->values.size(), 1u);
  EXPECT_EQ(read->values[0], value);
  EXPECT_EQ(node.dagda_node().space_founding().state(space), agree::SpaceState::working);
}

}  // namespace
}  // namespace dagda
