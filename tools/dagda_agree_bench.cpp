//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// dagda-agree-bench: what agree::DurableStore costs on a disk, recorded and never asserted. One
// JSON line a measurement:
//   device  appends of the value's length, each synced: what the disk itself allows;
//   keeps   keeps a second over some spaces, each with `depth` keeps unanswered at once. Dannan
//           0.14 sends a space one at a time, so depth 1 is what a hosted system sees today;
//   large   one value of exactly the limit kept, one a byte over refused, then the store opened
//           again and the value read back whole;
//   deltas  one value of each length in turn, kept whole and then changed by `delta` bytes a keep,
//           under the store's own fold rule and under one in proportion to the value (it is
//           written whole again when its deltas pass its own length): what a delta keep costs to
//           read, apply and summarise, and how much the disk is written for it;
//   open    a store filled to `open_gib` GiB of 1 MiB values under distinct names, then opened
//           again: what a restart costs per GiB held.

#include <sys/resource.h>

#include <algorithm>
#include <array>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dagda/agree/durable_store.h"
#include "dannan/contract/time_source.h"
#include "dannan/crypto/openssl/standard.h"
#include "dannan/status/log.h"
#include "dannan/storage/file_system.h"

namespace {

namespace agree = dannan::agree;
using dagda::agree::DurableStore;
using dagda::agree::DurableStoreOptions;
using Clock = std::chrono::steady_clock;

struct Options {
  std::filesystem::path directory;
  std::chrono::seconds length{10};
  size_t value = 128;
  size_t names = 1000;
  // 0: not measured.
  size_t large = 0;
  // 0: not measured.
  size_t open_gib = 0;
  // 0: not measured. The bytes one delta keep changes.
  size_t delta = 0;
  // The most delta keeps a measurement makes.
  size_t delta_keeps = 20000;
};

double seconds_since(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

// The most memory the process has held, in MiB.
double peak_mib() {
  rusage usage{};
  ::getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
  return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
  return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
}

agree::Held keep_of(const std::string& name, uint64_t counter, agree::Bytes value) {
  agree::Ballot ballot;
  ballot.counter = counter;
  ballot.node.bytes.fill(1);
  ballot.epoch.bytes.fill(2);
  agree::AcceptorState state;
  state.promised = state.accepted = state.changed_at = ballot;
  state.ancestry = {ballot};
  state.value = std::move(value);
  agree::Held held;
  held.slot.served = agree::ReplicaSet::of({ballot.node}, 1);
  held.names = {agree::Name(name.begin(), name.end())};
  held.states.push_back(std::move(state));
  return held;
}

// The process's adapters, made once by main(), the composition root, and lent to what it runs.
struct Root {
  const dannan::contract::SystemWallClock wall;
  dannan::storage::PosixFileSystem files;
  // Faults only: they go to stderr, so stdout is the figures.
  const std::shared_ptr<dannan::status::ConsoleSink> log = std::make_shared<dannan::status::ConsoleSink>(wall, dannan::status::LogLevel::warn);
  const dannan::crypto::openssl::StandardSuite crypto;
};

std::unique_ptr<DurableStore> open(Root& root, const std::filesystem::path& directory, const std::string& space, boost::asio::any_io_executor disk,
                                   boost::asio::any_io_executor completions, const DurableStoreOptions& options, DurableStore::Codec codec = {}) {
  const auto key = std::make_shared<const dagda::domain::StorageKey>(dannan::identity::Secret(std::array<uint8_t, 32>{1}));
  return std::make_unique<DurableStore>(DurableStore::Parts{root.files, directory / space, key, dagda::domain::domain_v1, space, std::move(disk),
                                                            std::move(completions), dannan::status::ScopedLogger(root.log, "agree"), root.crypto.suite()},
                                        std::move(codec), options);
}

void device(Root& root, const Options& options) {
  auto& files = root.files;
  const auto path = options.directory / "device";
  auto opened = files.open(path, dannan::storage::OpenMode::creating());
  if (!opened) throw std::runtime_error("cannot make " + path.string());
  const std::vector<uint8_t> bytes(options.value, 7);
  uint64_t count = 0;
  const auto start = Clock::now();
  while (Clock::now() - start < options.length) {
    if (!opened.value()->append(bytes) || !opened.value()->sync()) throw std::runtime_error("cannot write " + path.string());
    ++count;
  }
  std::printf("{\"what\":\"device\",\"bytes\":%zu,\"syncs_per_second\":%.1f}\n", options.value, static_cast<double>(count) / seconds_since(start));
}

void keeps(Root& root, const Options& options, size_t spaces, size_t depth) {
  boost::asio::io_context io;
  boost::asio::thread_pool disk(spaces);
  DurableStoreOptions store_options;
  store_options.fresh = true;
  std::vector<std::unique_ptr<DurableStore>> stores;
  for (size_t i = 0; i < spaces; ++i)
    stores.push_back(open(root, options.directory, "s" + std::to_string(spaces) + "d" + std::to_string(depth) + "n" + std::to_string(i), disk.get_executor(),
                          io.get_executor(), store_options));

  uint64_t sent = 0, kept = 0, refused = 0;
  size_t waiting = 0;
  const auto start = Clock::now();
  std::function<void(DurableStore&)> next = [&](DurableStore& store) {
    if (Clock::now() - start >= options.length) return;
    const auto counter = ++sent;
    ++waiting;
    store.keep(0, keep_of("name" + std::to_string(counter % options.names), counter, agree::Bytes(options.value, static_cast<uint8_t>(counter))),
               [&](agree::AcceptorStore::Kept answer) {
                 --waiting;
                 ++(answer.kept ? kept : refused);
                 next(store);
               });
  };
  auto work = boost::asio::make_work_guard(io);
  for (auto& store : stores)
    for (size_t i = 0; i < depth; ++i) next(*store);
  while (waiting > 0) io.run_one();
  const auto took = seconds_since(start);
  uint64_t syncs = 0;
  for (const auto& store : stores) syncs += store->figures().syncs;
  std::printf("{\"what\":\"keeps\",\"spaces\":%zu,\"depth\":%zu,\"bytes\":%zu,\"keeps_per_second\":%.1f,\"syncs_per_second\":%.1f,\"refused\":%llu}\n", spaces,
              depth, options.value, static_cast<double>(kept) / took, static_cast<double>(syncs) / took, static_cast<unsigned long long>(refused));
  stores.clear();
  disk.join();
}

void large(Root& root, const Options& options) {
  boost::asio::io_context io;
  boost::asio::thread_pool disk(1);
  auto work = boost::asio::make_work_guard(io);
  DurableStoreOptions store_options;
  store_options.fresh = true;
  store_options.max_value_bytes = options.large;
  auto store = open(root, options.directory, "large", disk.get_executor(), io.get_executor(), store_options);

  const auto keep = [&](uint64_t counter, size_t length) {
    agree::Bytes value(length);
    for (size_t i = 0; i < length; ++i) value[i] = static_cast<uint8_t>((i * 2654435761U) >> 24);
    std::optional<bool> answer;
    const auto start = Clock::now();
    store->keep(0, keep_of("large", counter, std::move(value)), [&](agree::AcceptorStore::Kept kept) { answer = kept.kept; });
    while (!answer) io.run_one();
    return std::pair(*answer, seconds_since(start));
  };
  const auto [kept, took] = keep(1, options.large);
  const auto keep_peak = peak_mib();
  const auto over = keep(2, options.large + 1).first;

  // The store's queued disk work outlives it and holds its lock until done: drained before the reopen.
  store.reset();
  disk.join();
  boost::asio::thread_pool again(1);
  const auto opening = Clock::now();
  store_options.fresh = false;
  store = open(root, options.directory, "large", again.get_executor(), io.get_executor(), store_options);
  const auto open_took = seconds_since(opening);
  std::optional<agree::Held> held;
  const auto loading = Clock::now();
  const std::vector<agree::Name> names{{'l', 'a', 'r', 'g', 'e'}};
  store->load(0, names, false, true, [&](agree::Held answer) { held = std::move(answer); });
  while (!held) io.run_one();
  const auto load_took = seconds_since(loading);
  bool whole = held->states.size() == 1 && held->states[0].value && held->states[0].value->size() == options.large;
  for (size_t i = 0; whole && i < options.large; ++i) whole = (*held->states[0].value)[i] == static_cast<uint8_t>((i * 2654435761U) >> 24);
  std::printf(
      "{\"what\":\"large\",\"bytes\":%zu,\"kept\":%s,\"one_over_kept\":%s,\"votes_after_reopen\":%s,\"read_back_whole\":%s,"
      "\"keep_seconds\":%.2f,\"open_seconds\":%.2f,\"load_seconds\":%.2f,\"keep_peak_mib\":%.0f,\"peak_mib\":%.0f}\n",
      options.large, kept ? "true" : "false", over ? "true" : "false", store->ready() ? "true" : "false", whole ? "true" : "false", took, open_took, load_took,
      keep_peak, peak_mib());
  store.reset();
  again.join();
}

// The processor time the process has used, in seconds: the disk's waits are not in it.
double cpu_seconds() {
  rusage usage{};
  ::getrusage(RUSAGE_SELF, &usage);
  const auto of = [](const timeval& time) { return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_usec) / 1e6; };
  return of(usage.ru_utime) + of(usage.ru_stime);
}

// A delta here is four bytes of offset, then the bytes written there: the value keeps its length,
// so every keep of a run costs the same.
std::optional<agree::Bytes> overwrite(const agree::Bytes& value, const agree::Bytes& delta) {
  if (delta.size() < 4) return std::nullopt;
  const size_t at =
      static_cast<size_t>(delta[0]) | static_cast<size_t>(delta[1]) << 8 | static_cast<size_t>(delta[2]) << 16 | static_cast<size_t>(delta[3]) << 24;
  if (at + delta.size() - 4 > value.size()) return std::nullopt;
  auto out = value;
  std::copy(delta.begin() + 4, delta.end(), out.begin() + static_cast<std::ptrdiff_t>(at));
  return out;
}

void deltas(Root& root, const Options& options, size_t bytes, bool proportional) {
  boost::asio::io_context io;
  boost::asio::thread_pool disk(1);
  auto work = boost::asio::make_work_guard(io);
  DurableStoreOptions store_options;
  store_options.fresh = true;
  if (proportional) {
    store_options.fold_bytes = bytes;
    store_options.fold_links = bytes;
  }
  DurableStore::Codec codec;
  codec.apply = overwrite;
  const std::string space = "deltas" + std::to_string(bytes) + (proportional ? "p" : "f");
  auto store = open(root, options.directory, space, disk.get_executor(), io.get_executor(), store_options, std::move(codec));

  const auto keep = [&](agree::Held held) {
    std::optional<agree::AcceptorStore::Kept> answer;
    const auto start = Clock::now();
    store->keep(0, held, [&](agree::AcceptorStore::Kept kept) { answer = std::move(kept); });
    while (!answer) io.run_one();
    if (!answer->kept) throw std::runtime_error("a delta keep was refused");
    return seconds_since(start);
  };
  agree::Bytes value(bytes);
  for (size_t i = 0; i < bytes; ++i) value[i] = static_cast<uint8_t>((i * 2654435761U) >> 24);
  keep(keep_of("value", 1, std::move(value)));

  // The file grows by a delta's frame at a keep and by the value's at a fold; a compaction
  // shrinks it, and that keep is left out of the bytes written.
  uint64_t counter = 1, written = 0, before_bytes = store->figures().file_bytes;
  double worst = 0;
  const auto cpu = cpu_seconds();
  const auto start = Clock::now();
  while (counter - 1 < options.delta_keeps && Clock::now() - start < options.length) {
    auto held = keep_of("value", counter + 1, {});
    auto& state = held.states[0];
    state.value.reset();
    state.has_value = true;
    state.base = state.accepted;
    state.base.counter = counter;
    const size_t at = (counter * 7919) % (bytes - options.delta + 1);
    agree::Bytes delta(4 + options.delta, static_cast<uint8_t>(counter));
    for (size_t i = 0; i < 4; ++i) delta[i] = static_cast<uint8_t>(at >> (8 * i));
    state.delta = std::move(delta);
    worst = std::max(worst, keep(std::move(held)));
    ++counter;
    const auto now_bytes = store->figures().file_bytes;
    if (now_bytes > before_bytes) written += now_bytes - before_bytes;
    before_bytes = now_bytes;
  }
  const auto took = seconds_since(start);
  const auto kept = static_cast<double>(counter - 1);
  std::printf(
      "{\"what\":\"deltas\",\"rule\":\"%s\",\"bytes\":%zu,\"delta\":%zu,\"keeps\":%.0f,\"ms_per_keep\":%.3f,\"cpu_ms_per_keep\":%.3f,"
      "\"worst_keep_ms\":%.1f,\"written_per_keep\":%.0f,\"peak_mib\":%.0f}\n",
      proportional ? "proportional" : "fixed", bytes, options.delta, kept, 1000.0 * took / kept, 1000.0 * (cpu_seconds() - cpu) / kept, 1000.0 * worst,
      static_cast<double>(written) / kept, peak_mib());
  store.reset();
  disk.join();
}

Options parse(int argc, char** argv) {
  Options out;
  for (int i = 1; i < argc; ++i) {
    const std::string_view flag = argv[i];
    if (i + 1 >= argc) throw std::invalid_argument(std::string(flag) + " needs a value");
    const std::string value = argv[++i];
    if (flag == "--dir")
      out.directory = value;
    else if (flag == "--seconds")
      out.length = std::chrono::seconds(std::stoul(value));
    else if (flag == "--value")
      out.value = std::stoul(value);
    else if (flag == "--names")
      out.names = std::max<size_t>(1, std::stoul(value));
    else if (flag == "--large")
      out.large = std::stoul(value);
    else if (flag == "--open-gib")
      out.open_gib = std::stoul(value);
    else if (flag == "--delta")
      out.delta = std::stoul(value);
    else if (flag == "--delta-keeps")
      out.delta_keeps = std::max<size_t>(1, std::stoul(value));
    else
      throw std::invalid_argument("unknown option " + std::string(flag));
  }
  if (out.directory.empty()) throw std::invalid_argument("--dir is needed: a directory that does not exist yet, on the disk to measure");
  return out;
}

}  // namespace

void opening(Root& root, const Options& options) {
  constexpr size_t value_bytes = size_t{1} << 20;
  const size_t count = options.open_gib << 10;
  boost::asio::io_context io;
  boost::asio::thread_pool disk(1);
  auto work = boost::asio::make_work_guard(io);
  DurableStoreOptions store_options;
  store_options.fresh = true;
  auto store = open(root, options.directory, "open", disk.get_executor(), io.get_executor(), store_options);

  // Kept 16 at a time, inside the queue bound (32 MiB by default), so the fill shares its syncs.
  uint64_t sent = 0, kept = 0;
  size_t waiting = 0;
  const auto filling = Clock::now();
  std::function<void()> next = [&] {
    if (sent >= count) return;
    const auto counter = ++sent;
    ++waiting;
    store->keep(0, keep_of("v" + std::to_string(counter), counter, agree::Bytes(value_bytes, static_cast<uint8_t>(counter))),
                [&](agree::AcceptorStore::Kept answer) {
                  --waiting;
                  if (answer.kept) ++kept;
                  next();
                });
  };
  for (size_t i = 0; i < 16; ++i) next();
  while (waiting > 0) io.run_one();
  const auto fill_took = seconds_since(filling);

  // The store's queued disk work outlives it and holds its lock until done: drained before the reopen.
  store.reset();
  disk.join();
  boost::asio::thread_pool again(1);
  const auto opening_at = Clock::now();
  store_options.fresh = false;
  store = open(root, options.directory, "open", again.get_executor(), io.get_executor(), store_options);
  const auto open_took = seconds_since(opening_at);
  std::printf(
      "{\"what\":\"open\",\"gib\":%zu,\"kept\":%llu,\"fill_seconds\":%.1f,\"votes_after_reopen\":%s,\"open_seconds\":%.2f,"
      "\"open_seconds_per_gib\":%.2f,\"peak_mib\":%.0f}\n",
      options.open_gib, static_cast<unsigned long long>(kept), fill_took, store->ready() ? "true" : "false", open_took,
      open_took / static_cast<double>(options.open_gib), peak_mib());
  store.reset();
  again.join();
}

int main(int argc, char** argv) {
  try {
    const auto options = parse(argc, argv);
    // Refused if it is there, so nothing already on the disk is measured or removed.
    if (!std::filesystem::create_directories(options.directory)) throw std::runtime_error(options.directory.string() + " exists");
    Root root;
    device(root, options);
    if (options.delta > 0) {
      // Delta keeps alone, at each length in turn under each rule; the other measurements are run without --delta.
      for (const size_t bytes : {size_t{16} << 10, size_t{64} << 10, size_t{256} << 10, size_t{1} << 20, size_t{4} << 20, size_t{16} << 20})
        for (const bool proportional : {false, true}) deltas(root, options, bytes, proportional);
      std::filesystem::remove_all(options.directory);
      return 0;
    }
    for (const size_t spaces : {size_t{1}, size_t{8}})
      for (const size_t depth : {size_t{1}, size_t{32}}) keeps(root, options, spaces, depth);
    if (options.large > 0) large(root, options);
    if (options.open_gib > 0) opening(root, options);
    std::filesystem::remove_all(options.directory);
    return 0;
  } catch (const std::exception& error) {
    std::cerr
        << "dagda-agree-bench: " << error.what()
        << "\nusage: dagda-agree-bench --dir DIR [--seconds N] [--value BYTES] [--names N] [--large BYTES] [--open-gib N] [--delta BYTES [--delta-keeps N]]\n";
    return 1;
  }
}
