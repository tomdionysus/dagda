//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/lease/lease_table.h"

#include <stdexcept>

namespace dagda::lease {

namespace {

constexpr uint8_t undotted_format = 1;
constexpr uint8_t dotted_format = 2;

bool needs_dotted_format(const LeaseEntry& entry) { return entry.dot.has_value() || entry.passed != 0; }

}  // namespace

void LeaseEntryTraits::encode(dannan::net::Writer& writer, const LeaseEntry& entry) {
  if (needs_dotted_format(entry)) {
    if (!entry.lease || entry.removed_unix_ms != 0) throw std::invalid_argument("a granted lease entry holds a lease and no tombstone");
    writer.u8(dotted_format);
    writer.string(entry.name);
    lease::encode(writer, *entry.lease);
    writer.u8(entry.dot ? 1 : 0);
    if (entry.dot) {
      writer.fixed(entry.dot->author.bytes);
      writer.u64(entry.dot->sequence);
    }
    writer.u64(entry.passed);
    return;
  }
  writer.u8(undotted_format);
  writer.string(entry.name);
  lease::encode(writer, entry.lease);
  writer.u64(entry.removed_unix_ms);
}

LeaseEntry LeaseEntryTraits::decode(dannan::net::Reader& reader) {
  const auto format = reader.u8();
  if (format != undotted_format && format != dotted_format) throw dannan::net::DecodeError("unknown lease entry format");
  LeaseEntry entry;
  entry.name = reader.string(max_lease_name);
  if (format == dotted_format) {
    entry.lease = decode_lease(reader);
    const auto dotted = reader.u8();
    if (dotted > 1) throw dannan::net::DecodeError("bad lease entry dot flag");
    if (dotted) {
      heads::Dot dot;
      dot.author.bytes = reader.fixed<16>();
      dot.sequence = reader.u64();
      if (!dot) throw dannan::net::DecodeError("bad lease entry dot");
      entry.dot = dot;
    }
    entry.passed = reader.u64();
    // One form for one entry: a head is replayed by its hash.
    if (!needs_dotted_format(entry)) throw dannan::net::DecodeError("a lease entry in the wrong format");
    return entry;
  }
  entry.lease = decode_optional_lease(reader);
  entry.removed_unix_ms = reader.u64();
  return entry;
}

}  // namespace dagda::lease
