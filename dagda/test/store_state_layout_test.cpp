//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// "Refusing unversioned storage", its state half: the state directory's
// layout marker, Dagda's, naming the one layout and the domain.
//
// Moved from Macha's tests/test_storage_v18.cpp (develop 5a06d3c), every
// assertion kept: the state half of test_unversioned_state_is_refused (its
// backend half is ANonEmptyUnversionedBackendIsRefused). Macha drove it
// through a whole node's start; here the marker is opened as the node's start
// opened it. Macha's own v18 marker is refused since step 6b (the maintainer,
// 2026-11-04 night): the migration is manual, and the refusal names it.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "dagda/store/state_layout.h"
#include "dagda/test/fixtures/full_disk.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::store {
namespace {

const SealingScheme v1 = SealingScheme::v19(domain::domain_v1);

std::string read_all(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The tests' ports: the file system the marker is written through.
class StoreStateLayout : public ::testing::Test {
 protected:
  std::string refusal(const std::filesystem::path& state) {
    try {
      open_state_layout(state, v1, ports.files());
    } catch (const std::exception& error) {
      return error.what();
    }
    return {};
  }

  // Macha's assertion was its "fresh namespace" wording; Dagda's says the state
  // is not one it opens and names the path (step 7a).
  bool refused_for_a_fresh_namespace(const std::filesystem::path& state) {
    const auto why = refusal(state);
    return why.find("not a Dagda v19 or v20 state") != std::string::npos && why.find(state.string()) != std::string::npos;
  }

  test::TestPorts ports;
};

// Macha: test_unversioned_state_is_refused, its state half. A state
// directory holding an older layout's files and no marker is refused, and
// left as it was.
TEST_F(StoreStateLayout, ANonEmptyUnversionedStateIsRefused) {
  dannan::test::TempDir dir;
  const auto state = dir.path() / "old-state";
  std::filesystem::create_directories(state);
  std::ofstream(state / "metadata.bin") << "old namespace";
  EXPECT_TRUE(refused_for_a_fresh_namespace(state));
  EXPECT_FALSE(std::filesystem::exists(state / "storage-layout"));
}

// The one layout's marker, byte for byte: an empty directory (the storage
// lock's file aside) is marked with the layout and the domain, and opens
// again marked.
TEST_F(StoreStateLayout, AFreshStateIsMarkedWithLayoutV20sBytes) {
  dannan::test::TempDir dir;
  const auto state = dir.path() / "state";
  std::filesystem::create_directories(state);
  std::ofstream(state / ".macha.lock") << "";
  open_state_layout(state, v1, ports.files());
  EXPECT_EQ(read_all(state / "storage-layout"), "dagda-state-layout-v20 827b07101d79d9d84a433d8e9cb262ca\n");
  // Marked, it accepts whatever else the state holds.
  std::ofstream(state / "node-id") << "0123";
  open_state_layout(state, v1, ports.files());
  // A missing directory is an empty one.
  open_state_layout(dir.path() / "new", v1, ports.files());
  EXPECT_EQ(read_all(dir.path() / "new" / "storage-layout"), "dagda-state-layout-v20 827b07101d79d9d84a433d8e9cb262ca\n");
}

// For Macha the state directory is the node's one, Dannan's too (NodeOptions::state):
// before the store opens, its host has written there (Dannan's node id and custody,
// Macha's accounts and its playback figures). A fresh store is begun beside them, and
// they are left as they were. Found by Macha's port (its first full suite, 2026-11-17):
// every fresh node was refused.
TEST_F(StoreStateLayout, AFreshStateBesideItsHostsFilesIsBegun) {
  dannan::test::TempDir dir;
  const auto state = dir.path() / "state";
  std::filesystem::create_directories(state / "identity");
  std::filesystem::create_directories(state / "playback");
  const std::vector<std::filesystem::path> host{
      state / "node-id",    state / "identity" / "custody", state / "users", state / "initial-root-password", state / "playback" / "transcode-rates.json",
      state / ".macha.lock"};
  for (const auto& path : host) std::ofstream(path) << "the host's: " << path.filename().string();
  open_state_layout(state, v1, ports.files());
  EXPECT_EQ(read_all(state / "storage-layout"), "dagda-state-layout-v20 827b07101d79d9d84a433d8e9cb262ca\n");
  for (const auto& path : host) EXPECT_EQ(read_all(path), "the host's: " + path.filename().string());
  open_state_layout(state, v1, ports.files());
}

// What a store keeps in its state directory, a file or a directory, with no marker is
// refused, beside its host's files or alone: Dagda's own (its ledgers, claims, CONTROL
// objects, backend identities, maintenance figures, heads) and an older store's
// (Macha's metadata, its survey and repair position, an older namespace's file). It is
// never read as v19, and the state is left as it was.
TEST_F(StoreStateLayout, AnUnmarkedStateHoldingAStoresFilesIsRefused) {
  for (const std::string name :
       {"ledger", "retention", "metadata-objects", "backend-identities", "maintenance", "heads", "metadata", "availability", "repair", "metadata.bin"}) {
    for (const bool as_directory : {false, true}) {
      dannan::test::TempDir dir;
      const auto state = dir.path() / "state";
      std::filesystem::create_directories(state);
      std::ofstream(state / "node-id") << "0123";
      if (as_directory)
        std::filesystem::create_directories(state / name);
      else
        std::ofstream(state / name) << "a store's";
      EXPECT_TRUE(refused_for_a_fresh_namespace(state)) << name << (as_directory ? "/" : "") << ": " << refusal(state);
      EXPECT_NE(refusal(state).find(name), std::string::npos) << name;
      EXPECT_FALSE(std::filesystem::exists(state / "storage-layout")) << name;
    }
  }
}

// A marker naming another layout is refused.
TEST_F(StoreStateLayout, AnotherLayoutIsRefused) {
  dannan::test::TempDir dir;
  const auto state = dir.path() / "state";
  std::filesystem::create_directories(state);
  std::ofstream(state / "storage-layout", std::ios::binary) << "dagda-state-layout-v19 827b07101d79d9d84a433d8e9cb262ca\n";
  open_state_layout(state, v1, ports.files());
  std::ofstream(state / "storage-layout", std::ios::binary | std::ios::trunc) << "macha-state-layout-v17\n";
  EXPECT_TRUE(refused_for_a_fresh_namespace(state));
}

// A state the released Dagda left is v19: its claims name no space. Opened here it says v20
// before anything else is written, since a claim that names its space is one the older store
// does not know of, and it would free what the claim holds.
TEST_F(StoreStateLayout, AV19StateIsBroughtUpAtItsOpen) {
  dannan::test::TempDir dir;
  const auto state = dir.path() / "state";
  std::filesystem::create_directories(state / "retention");
  std::ofstream(state / "retention" / "ledger") << "1\n";
  std::ofstream(state / "storage-layout", std::ios::binary) << "dagda-state-layout-v19 827b07101d79d9d84a433d8e9cb262ca\n";
  open_state_layout(state, v1, ports.files());
  EXPECT_EQ(read_all(state / "storage-layout"), "dagda-state-layout-v20 827b07101d79d9d84a433d8e9cb262ca\n");
  EXPECT_EQ(read_all(state / "retention" / "ledger"), "1\n") << "the ledger's own open brings the ledger up, after the marker";
  open_state_layout(state, v1, ports.files());
}

// Another domain's state is refused in either layout, saying which it is, and left as it was.
TEST_F(StoreStateLayout, AnotherDomainsStateIsRefusedInEitherLayout) {
  for (const std::string layout : {"dagda-state-layout-v19", "dagda-state-layout-v20"}) {
    dannan::test::TempDir dir;
    const auto state = dir.path() / "state";
    std::filesystem::create_directories(state);
    const auto marked = layout + " 00112233445566778899aabbccddeeff\n";
    std::ofstream(state / "storage-layout", std::ios::binary) << marked;
    EXPECT_NE(refusal(state).find("another domain"), std::string::npos) << refusal(state);
    EXPECT_EQ(read_all(state / "storage-layout"), marked);
  }
}

// A v19 state whose new marker cannot be written is not opened, and is v19 still.
TEST_F(StoreStateLayout, AStateThatCannotBeMarkedIsNotOpened) {
  dannan::test::TempDir dir;
  const auto state = dir.path() / "state";
  std::filesystem::create_directories(state);
  std::ofstream(state / "storage-layout", std::ios::binary) << "dagda-state-layout-v19 827b07101d79d9d84a433d8e9cb262ca\n";
  std::ofstream(dir.path() / "empty") << "";
  {
    const test::FullAt full(dir.path() / "empty", 0);
    EXPECT_FALSE(refusal(state).empty());
  }
  EXPECT_EQ(read_all(state / "storage-layout"), "dagda-state-layout-v19 827b07101d79d9d84a433d8e9cb262ca\n");
  EXPECT_EQ(refusal(state), "");
}

// Macha's v18 marker is refused with a reason that names the migration and
// the state path, and the marker is left as Macha wrote it: the store never
// migrates on its own.
TEST_F(StoreStateLayout, AV18StateIsRefusedNamingTheMigration) {
  dannan::test::TempDir dir;
  const auto state = dir.path() / "state";
  std::filesystem::create_directories(state);
  std::ofstream(state / "storage-layout", std::ios::binary) << "macha-state-layout-v18\n";
  const auto why = refusal(state);
  EXPECT_NE(why.find("layout v18"), std::string::npos) << why;
  EXPECT_NE(why.find("dagda-migrate --state " + state.string()), std::string::npos) << why;
  EXPECT_EQ(read_all(state / "storage-layout"), "macha-state-layout-v18\n");
  EXPECT_EQ(migrate_first(state).find("layout v18 (Macha's) is not opened by the store"), 0u);
}

}  // namespace
}  // namespace dagda::store
