//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// dagda-restamp: rewrites an hlc register space whose stamps are ahead of time, on a stopped
// node (dagda/heads/offline_restamp.h; docs/guide/time.md, "Rewriting a space stamped ahead").
// Every node holding the space runs it, with the same head and the same --at.
//
//   dagda-restamp --state DIR --node-state DIR --cluster-key FILE KEY --space NAME [--control DIR] --print
//   dagda-restamp --state DIR --node-state DIR --cluster-key FILE KEY --space NAME [--control DIR]
//                 --head HEX --at UNIX_MS [--max-ahead-ms N]
//   dagda-restamp --version
//
// --state, --node-state, --cluster-key, --control and KEY are dagda-migrate's. --print shows the
// head, the generation a restamp writes, the highest stamp beside the wall and the registers
// ahead, on one line. --head and --at rewrite that head: every register stamped above --at's
// millisecond is given a new stamp, in order, at or below the wall. --max-ahead-ms is the node's
// NodeConfig::hlc_max_ahead (5000 unless set), which the clock ceiling's report is judged by.
//
// Exit 0 when the head was printed or rewritten (or was already the rewrite asked for); 1 when
// refused or failed, the reason on stderr, nothing written to the space; 2 for a usage error.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "dagda/domain/storage_key.h"
#include "dagda/heads/offline_restamp.h"
#include "dagda/store/local_store_files.h"
#include "dagda/version.h"
#include "dannan/contract/time_source.h"
#include "dannan/crypto/algorithm.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/crypto/openssl/standard.h"
#include "dannan/encoding/base.h"
#include "dannan/identity/clock_ceiling.h"
#include "dannan/identity/cluster_key.h"
#include "dannan/identity/key_custody.h"
#include "dannan/identity/node_identity.h"
#include "dannan/status/log.h"
#include "dannan/status/observation.h"
#include "dannan/storage/file_system.h"
#include "dannan/supervise/startup.h"
#include "dannan/supervise/supervised.h"

namespace {

struct Arguments {
  std::map<std::string, std::string> options;
  bool print = false;
  bool version = false;
};

Arguments parse(int argc, char** argv) {
  Arguments out;
  for (int i = 1; i < argc; ++i) {
    const std::string option = argv[i];
    if (option == "--version") {
      out.version = true;
      continue;
    }
    if (option == "--print") {
      out.print = true;
      continue;
    }
    if (option.rfind("--", 0) != 0 || i + 1 >= argc) throw std::invalid_argument("expected --option value, at " + option);
    out.options[option.substr(2)] = argv[++i];
  }
  return out;
}

std::string need(const Arguments& arguments, const std::string& name) {
  const auto found = arguments.options.find(name);
  if (found == arguments.options.end()) throw std::invalid_argument("--" + name + " is required");
  return found->second;
}

uint64_t number(const Arguments& arguments, const std::string& name) {
  const auto text = need(arguments, name);
  size_t used = 0;
  uint64_t value = 0;
  try {
    value = std::stoull(text, &used);
  } catch (const std::exception&) {
    used = 0;
  }
  if (used != text.size() || text.empty() || text.front() == '-') throw std::invalid_argument("--" + name + " is a whole number, not " + text);
  return value;
}

dagda::heads::Hash256 head_option(const Arguments& arguments) {
  const auto text = need(arguments, "head");
  dagda::heads::Hash256 out{};
  const auto bytes = dannan::encoding::unhex(text);
  if (!bytes || bytes->size() != out.bytes.size()) throw std::invalid_argument("--head is a head id of 64 hex digits, as --print gives it");
  std::copy(bytes->begin(), bytes->end(), out.bytes.begin());
  return out;
}

dannan::identity::KeySource key_source(const Arguments& arguments) {
  if (const auto env = arguments.options.find("passphrase-env"); env != arguments.options.end()) {
    const char* value = std::getenv(env->second.c_str());
    if (!value || !*value) throw std::invalid_argument("the passphrase variable " + env->second + " is empty");
    const std::string passphrase(value);
    return dannan::identity::KeySource::typed_passphrase(
        [passphrase] { return dannan::identity::Secret(std::span(reinterpret_cast<const uint8_t*>(passphrase.data()), passphrase.size())); });
  }
  if (const auto credential = arguments.options.find("credential"); credential != arguments.options.end()) {
    const auto directory =
        arguments.options.contains("credentials-dir") ? std::filesystem::path(arguments.options.at("credentials-dir")) : std::filesystem::path();
    return dannan::identity::KeySource::systemd_credential(credential->second, directory);
  }
  throw std::invalid_argument("the custody key's source: --passphrase-env VAR or --credential NAME");
}

constexpr const char* usage =
    "usage: dagda-restamp --state DIR --node-state DIR --cluster-key FILE (--passphrase-env VAR | --credential NAME [--credentials-dir DIR])\n"
    "                     --space NAME [--control DIR] --print\n"
    "       dagda-restamp --state DIR --node-state DIR --cluster-key FILE KEY --space NAME [--control DIR]\n"
    "                     --head HEX --at UNIX_MS [--max-ahead-ms N]\n"
    "       dagda-restamp --version\n";

}  // namespace

int main(int argc, char** argv) {
  Arguments arguments;
  try {
    arguments = parse(argc, argv);
    if (arguments.version) {
      std::printf("%s (dannan %s)\n", dagda::library_version(), dagda::dannan_version_built_against());
      return 0;
    }
    if (argc < 2) throw std::invalid_argument("no arguments");
    if (arguments.print == arguments.options.contains("head")) throw std::invalid_argument("either --print, or --head with --at");
  } catch (const std::invalid_argument& error) {
    std::cerr << "dagda-restamp: " << error.what() << "\n" << usage;
    return 2;
  }
  try {
    const std::filesystem::path state = need(arguments, "state");
    const std::filesystem::path node_state = need(arguments, "node-state");
    dagda::heads::OfflineRestampTarget target;
    target.state = state;
    target.space = need(arguments, "space");
    if (arguments.options.contains("control")) target.control = arguments.options.at("control");
    std::optional<dagda::heads::Hash256> head;
    uint64_t at_ms = 0;
    if (!arguments.print) {
      head = head_option(arguments);
      at_ms = number(arguments, "at");
    }
    const auto max_ahead = std::chrono::milliseconds(arguments.options.contains("max-ahead-ms") ? number(arguments, "max-ahead-ms") : 5000);

    // The composition root: the process's adapters, made once here and lent to the library.
    const dannan::contract::SteadyTimeSource steady;
    const dannan::contract::SystemWallClock wall;
    dannan::storage::PosixFileSystem files;
    dagda::store::PosixLocalStoreFiles store_files;
    const auto sink = std::make_shared<dannan::status::ConsoleSink>(wall);
    dannan::supervise::SupervisedThreads threads(&wall, &steady, sink);
    dannan::status::Observations observations;
    dannan::supervise::StartupProgress progress;

    // The keys as dagda-migrate makes them: domain v1's storage key from the cluster key file
    // loaded as version 1, and the node-local key from custody (the bridge, until the v20 cut).
    const dannan::crypto::openssl::EvpHash sha256(dannan::crypto::algorithm::sha256);
    const auto v1 = dannan::identity::load_cluster_key(files, need(arguments, "cluster-key"), sha256,
                                                       std::make_shared<const dannan::crypto::openssl::EvpHkdf>(dannan::crypto::algorithm::sha256),
                                                       dannan::identity::cluster_key_v1);
    const dannan::crypto::openssl::StandardSuite crypto(dannan::crypto::algorithm::es256);
    dagda::heads::OfflineRestampKeys keys;
    keys.content = std::make_shared<const dagda::domain::StorageKey>(v1.derive(dagda::domain::storage_key_label_v1, 32));
    keys.node_local = std::make_shared<const dagda::domain::StorageKey>(dagda::domain::StorageKey::derive_node_local(
        dannan::identity::KeyCustody::open(files, node_state, key_source(arguments), crypto.suite()), crypto.suite().kdf_v1));
    // Read, never made: load_or_create would mint an id no disk carries.
    const auto node = dannan::identity::load_node_id(node_state, files);
    if (!node) throw std::runtime_error("no node-id in " + node_state.string() + ": --node-state is the directory holding the id the node's disks carry");
    target.self = *node;

    const dagda::heads::OfflineRestampPorts ports{files,   store_files,  wall,     steady,
                                                  threads, observations, progress, dannan::status::ScopedLogger(sink, "dagda.restamp")};
    if (arguments.print) {
      std::cout << dagda::heads::offline_restamp_view(target, keys, ports).line() << "\n";
      return 0;
    }
    const auto result = dagda::heads::offline_restamp(target, keys, ports, *head, at_ms);
    std::cout << result.line() << "\n";
    // This node has a key custody (the tool opened it), so its ceiling is sealed there; a plain
    // file is read where one was left.
    const auto ceiling = dannan::identity::read_clock_ceiling(files, node_state);
    std::cout << dagda::heads::offline_restamp_ceiling_report(ceiling, true, wall.unix_ms(), max_ahead) << "\n";
    return 0;
  } catch (const std::invalid_argument& error) {
    std::cerr << "dagda-restamp: " << error.what() << "\n" << usage;
    return 2;
  } catch (const std::exception& error) {
    std::cerr << "dagda-restamp: " << error.what() << "\n";
    return 1;
  }
}
