//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Layout v20's ids (TODO/2026-12-06-layout-v20.md, "What is hashed"): every SHA-256 becomes
// SHA-384, taken through the Hash port the root chose. The prepare phase computes them beside
// v19's, so they exist before the cut. The expected values were computed outside Dagda from the
// design (Python's hashlib); "abc" and the empty message are FIPS 180-4's.

#include <gtest/gtest.h>

#include <stdexcept>
#include <string_view>

#include "dagda/domain/domain_id.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/store/object_id.h"
#include "dannan/crypto/algorithm.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/encoding/base.h"

namespace dagda {
namespace {

using dannan::encoding::hex;

const dannan::crypto::openssl::EvpHash sha384{dannan::crypto::algorithm::sha384};
const dannan::crypto::openssl::EvpHash sha256{dannan::crypto::algorithm::sha256};

store::Bytes bytes_of(std::string_view text) { return store::Bytes(text.begin(), text.end()); }

dannan::identity::NodeId node_of(uint8_t first) {
  dannan::identity::NodeId out;
  for (size_t i = 0; i < 16; ++i) out.bytes[i] = static_cast<uint8_t>(first + i);
  return out;
}

// An object's v20 id is the SHA-384 of its plaintext, forty-eight bytes.
TEST(LayoutV20Ids, AnObjectIdIsTheSha384OfThePlaintext) {
  EXPECT_EQ(hex(store::object_id_v20(sha384, bytes_of("abc")).bytes),
            "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7");
  EXPECT_EQ(hex(store::object_id_v20(sha384, {}).bytes), "38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da274edebfe76f65fbd51ad2f14898b95b");
}

// Domain v2 is v1's counterpart: the first sixteen bytes of SHA-384("dagda/domain/2").
TEST(LayoutV20Ids, DomainV2IsFixedAndWellKnown) {
  EXPECT_EQ(domain::to_string(domain::domain_v2), "57d5a63794565cadc43f5dcf4ec800c4");
  EXPECT_EQ(hex(sha384.digest(bytes_of("dagda/domain/2"))).substr(0, 32), domain::to_string(domain::domain_v2));
  EXPECT_NE(domain::domain_v2, domain::domain_v1);
}

// A node's v20 node-local domain: the first sixteen bytes of SHA-384("dagda/node-local/2" ||
// node id); one per node, never v19's.
TEST(LayoutV20Ids, ANodeLocalDomainIsTheNodesOwn) {
  const auto node = node_of(0x10);
  EXPECT_EQ(domain::to_string(domain::node_local_domain_v2(sha384, node)), "e4ae2ad295fb13543eed4b870f6e3251");
  EXPECT_NE(domain::node_local_domain_v2(sha384, node), domain::node_local_domain_v2(sha384, node_of(0x11)));
  EXPECT_NE(domain::node_local_domain_v2(sha384, node), domain::node_local_domain(node));
}

// A space's v20 id: SHA-384("dagda/space/2" || domain || name).
TEST(LayoutV20Ids, ASpaceIdIsTheSha384OfItsDomainAndName) {
  EXPECT_EQ(hex(heads::space_id_v20(sha384, domain::domain_v1, "macha/metadata").bytes),
            "fed8d7b693ee1a2a103bf05bd1ecd1c4e7e67e23a17d0edf0dfe4c0bdd74bee63f542f2a801ae03e072fb37676d7f862");
  EXPECT_NE(heads::space_id_v20(sha384, domain::domain_v1, "a"), heads::space_id_v20(sha384, domain::domain_v1, "b"));
  EXPECT_NE(heads::space_id_v20(sha384, domain::domain_v2, "a"), heads::space_id_v20(sha384, domain::domain_v1, "a"));
}

// A hash whose digest is not forty-eight bytes cannot make a v20 id: refused, never truncated
// or padded.
TEST(LayoutV20Ids, AHashOfAnotherSizeIsRefused) {
  EXPECT_THROW(store::object_id_v20(sha256, bytes_of("abc")), std::invalid_argument);
  EXPECT_THROW(heads::space_id_v20(sha256, domain::domain_v1, "a"), std::invalid_argument);
  EXPECT_THROW(domain::node_local_domain_v2(sha256, node_of(0x10)), std::invalid_argument);
}

}  // namespace
}  // namespace dagda
