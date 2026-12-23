//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A register agreed by Dannan's agreement and kept by dagda::agree::DurableStore: written, the
// process's state dropped, the same directory opened again, and read back. One node is its own
// replica set here, and the Agreement is built directly, so the example needs no cluster; a hosted
// system uses Context::agreement() of its Dannan node, and everything else is the same.

#include "dannan/agree/agreement.h"

#include <gtest/gtest.h>

#include <array>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "dagda/agree/durable_store.h"
#include "dannan/contract/time_source.h"
#include "dannan/crypto/openssl/standard.h"
#include "dannan/storage/file_system.h"
#include "dannan/test/fixtures/recording_sink.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace {

namespace agree = dannan::agree;
using dagda::agree::DurableStore;
using dagda::agree::DurableStoreOptions;
using dannan::identity::NodeId;

constexpr std::chrono::seconds deadline{10};

agree::Bytes bytes(std::string_view text) { return agree::Bytes(text.begin(), text.end()); }

NodeId id_of(uint8_t fill) {
  NodeId id{};
  id.bytes.fill(fill);
  return id;
}

// One run of the process, over a directory that outlives it.
class Process {
 public:
  // `epoch` is new at every start, so no ballot is ever used twice; Dannan's node makes its own.
  Process(const std::filesystem::path& directory, uint8_t epoch, bool fresh)
      : _agreement(
            _io.get_executor(), _self, id_of(epoch), agree::Agreement::Table{agree::default_slots, agree::ReplicaSet::of({_self}, 0)},
            [](const NodeId&, dannan::net::MessageType, dannan::net::Bytes, std::chrono::milliseconds, std::chrono::milliseconds, dannan::net::Progress,
               auto done) { done(std::nullopt, "no other node"); },
            [](const NodeId&, const std::string&) { return true; }, &_steady) {
    DurableStoreOptions options;
    options.fresh = fresh;
    // On a node the key is the node-local one: StorageKey::require_node_local(context.identity()).
    const auto key = std::make_shared<const dagda::domain::StorageKey>(dannan::identity::Secret(std::array<uint8_t, 32>{1, 2, 3}));
    _store = std::make_shared<DurableStore>(
        DurableStore::Parts{_files, directory, key, dagda::domain::domain_v1, "example", _disk.get_executor(), _io.get_executor(),
                            dannan::status::ScopedLogger(std::make_shared<dannan::test::RecordingSink>(), "agree"), _crypto.suite()},
        DurableStore::Codec{}, options);
    _agreement.serve("example", "example", _store);
  }
  ~Process() {
    _agreement.unserve("example");
    _store.reset();
    _disk.join();
  }
  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;

  bool may_vote() const { return _store->ready(); }

  agree::Outcome put(const agree::Name& name, const agree::Bytes& value) {
    return wait([&](auto done) {
      const auto change = [value](std::span<const std::optional<agree::Bytes>>) {
        agree::Changed out;
        out.values = {value};
        return out;
      };
      _agreement.change("example", slot(name), {name}, {_self}, 0, change, {}, deadline, _io.get_executor(), done);
    });
  }
  agree::Outcome get(const agree::Name& name) {
    return wait([&](auto done) { _agreement.read("example", slot(name), {name}, {_self}, 0, {}, deadline, _io.get_executor(), done); });
  }

 private:
  agree::Slot slot(const agree::Name& name) const { return agree::slot_of(name, _agreement.table().slots); }
  // Runs the io context until the call has answered; every call ends by its deadline.
  template <class Start>
  agree::Outcome wait(Start&& start) {
    const auto out = std::make_shared<std::optional<agree::Outcome>>();
    start([out](agree::Outcome outcome) { *out = std::move(outcome); });
    while (!*out) _io.run_one();
    return **out;
  }

  const NodeId _self = id_of(1);
  // On a node these are the root's, the ones every component is given.
  const dannan::contract::SteadyTimeSource _steady;
  dannan::storage::PosixFileSystem _files;
  dannan::crypto::openssl::StandardSuite _crypto;
  boost::asio::io_context _io;
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> _work{_io.get_executor()};
  // The store's reads, writes and syncs block, so they have a thread of their own.
  boost::asio::thread_pool _disk{1};
  agree::Agreement _agreement;
  std::shared_ptr<DurableStore> _store;
};

TEST(Example, Agreement) {
  const dannan::test::TempDir state;
  const auto name = bytes("owner");

  // The first start ever: this node id has never voted in the space, so its empty store may vote.
  {
    Process first(state.path(), 1, true);
    ASSERT_TRUE(first.may_vote());
    const auto written = first.put(name, bytes("node one"));
    ASSERT_TRUE(written.committed) << written.why;
  }

  // Started again. The host no longer says fresh, and need not: the files say the store is whole.
  Process second(state.path(), 2, false);
  ASSERT_TRUE(second.may_vote());
  const auto read = second.get(name);
  ASSERT_TRUE(read.committed) << read.why;
  ASSERT_EQ(read.values.size(), 1u);
  EXPECT_EQ(read.values[0], bytes("node one"));

  // A store that finds nothing, and is not told the space is fresh, does not vote: its disk may
  // have been lost. Agreement::recover() catches it up from the other replicas.
  const dannan::test::TempDir replaced;
  EXPECT_FALSE(Process(replaced.path(), 3, false).may_vote());
}

}  // namespace
