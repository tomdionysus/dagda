//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include "dagda/store/local_store_files.h"
#include "dagda/test/fixtures/crypto.h"
#include "dannan/ports.h"
#include "dannan/test/fixtures/root_ports.h"

namespace dagda::test {

/// The tests' composition root: the crypto ports (CryptoRoot) and the ports outside the process
/// (Dannan's RootPorts: the steady clock, the real wall clock, the POSIX file system, an empty
/// environment and a console sink), and the store's POSIX files. A fixture holds one and hands its parts on; nothing in a test
/// names a clock, a file system or a sink of its own beyond the stepped ones it drives. Not
/// copyable: the ports refer into it.
struct TestPorts {
  /// The crypto suites the node, custody and the wrap take.
  CryptoRoot crypto;
  /// The ports outside the process, on `crypto`'s suite.
  dannan::test::RootPorts root{crypto.dannan()};
  /// The POSIX device a store's packs and objects are read and written through.
  store::PosixLocalStoreFiles posix_store_files;

  TestPorts() = default;
  TestPorts(const TestPorts&) = delete;
  TestPorts& operator=(const TestPorts&) = delete;

  /// The real steady clock.
  const dannan::contract::TimeSource& steady() { return root.ports().time; }
  /// The real wall clock.
  const dannan::contract::WallClock& wall() { return root.ports().wall; }
  /// The POSIX file system every durable file is written through.
  dannan::storage::FileSystem& files() { return root.files(); }
  /// The store files every store of a node built on these ports uses.
  store::LocalStoreFiles& store_files() { return posix_store_files; }
  /// The ports a Dannan node is built on, with any of them replaced by `with`'s.
  dannan::Ports ports(dannan::test::RootPorts::With with) { return root.ports(with); }
  /// The ports a Dannan node is built on.
  dannan::Ports ports() { return root.ports(); }
};

}  // namespace dagda::test
