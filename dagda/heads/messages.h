//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dagda/export.h"
#include "dagda/heads/record.h"
#include "dagda/heads/replica.h"
#include "dagda/heads/sealed_file.h"
#include "dannan/context.h"
#include "dannan/net/routes.h"

// The heads' messages on Dannan (the plan's 2.3). The payloads are the forms record.h
// writes, byte for byte what a peer of the space's owner exchanged, so nothing about a
// record or a certificate is new on the wire. Every type is on the CONTROL lane in any
// class, as the callers choose control, read-ahead and speculative; the three that
// change a replica run in arrival order per peer, on Dannan's ordered pool.
//
// A type is its name, and the name is the owner's to give (`Types`): Dannan registers a
// type by its name and works its number out from it, so an owner that calls these
// messages something of its own says so and agrees nothing with Dagda. `register_types`
// adds exactly what it is given, and a node with NodeOptions::heads off adds nothing, so
// a registration its owner makes itself stands alone.
namespace dagda::heads::message {

using dannan::net::MessageType;

// A message type by its name, "system/message", with the number the name gives, worked
// out once. It stands wherever a MessageType does.
class DAGDA_EXPORT Named {
 public:
  // Throws std::invalid_argument for a name that is not well formed (Dannan's rule:
  // printable ASCII, no space, a '/' with something on both sides).
  Named(std::string name) : _name(std::move(name)), _type(dannan::net::message_type(_name)) {}  // NOLINT(google-explicit-constructor)
  Named(const char* name) : Named(std::string(name)) {}                                         // NOLINT(google-explicit-constructor)

  const std::string& name() const noexcept { return _name; }
  MessageType type() const noexcept { return _type; }
  operator MessageType() const noexcept { return _type; }  // NOLINT(google-explicit-constructor)

 private:
  std::string _name;
  MessageType _type;
};

// Dagda's own names. An owner replaces any of them. The reply to the two puts, the
// accept and has_history_entry is the store's bool_reply, which they share.
struct DAGDA_EXPORT Types {
  // Change a replica, in arrival order per peer.
  Named put_history_entry{"dagda/heads/put_history_entry"};
  Named put_commit{"dagda/heads/put_commit"};
  Named accept_commit{"dagda/heads/accept_commit"};
  // Read one.
  Named get_history_entry{"dagda/heads/get_history_entry"};
  Named has_history_entry{"dagda/heads/has_history_entry"};
  Named get_heads{"dagda/heads/get_heads"};
  Named get_history_record{"dagda/heads/get_history_record"};
  Named get_committed{"dagda/heads/get_committed"};
  Named get_current{"dagda/heads/get_current"};
  Named get_identity{"dagda/heads/get_identity"};
  Named get_authors{"dagda/heads/get_authors"};
  // One way, to every peer.
  Named notice{"dagda/heads/notice"};
  // Replies.
  Named record_reply{"dagda/heads/record_reply"};
  Named identity_reply{"dagda/heads/identity_reply"};
  Named history_entry_reply{"dagda/heads/history_entry_reply"};
  Named heads_reply{"dagda/heads/heads_reply"};
  Named authors_reply{"dagda/heads/authors_reply"};
};

// Registers each type's wire rules (not their handlers) on `routes`, by its name. Before
// the node starts: Dannan refuses registration after. Throws as Routes::add does, so a
// name already taken, or one whose number another name holds, refuses the node.
DAGDA_EXPORT void register_types(dannan::Routes& routes, const Types& types);

// get_history_entry, get_history_record, has_history_entry: the hash.
DAGDA_EXPORT Bytes encode_hash(const Hash256& hash);
DAGDA_EXPORT Hash256 decode_hash(std::span<const uint8_t> payload);

// notice: the generation.
DAGDA_EXPORT Bytes encode_notice(uint64_t generation);
DAGDA_EXPORT uint64_t decode_notice(std::span<const uint8_t> payload);

// identity_reply: the generation, then the hash.
DAGDA_EXPORT Bytes encode_identity(const HeadIdentity& identity);
DAGDA_EXPORT HeadIdentity decode_identity(std::span<const uint8_t> payload);

/// accept_commit: a head's certificate, and what the sender knows is closed beside that head.
struct AcceptedCommit {
  Acceptance acceptance;  ///< The head's certificate, as record.h writes it.
  HeadClock closed_puts;  ///< Per author, the number up to which its puts are closed beside the head; none where not known.
};
/// The certificate's length as a u32 and its bytes, then the numbers as a clock.
DAGDA_EXPORT Bytes encode_accept(const AcceptedCommit& accepted);
/// Throws DecodeError for anything else, a form cut short or trailed included.
DAGDA_EXPORT AcceptedCommit decode_accept(std::span<const uint8_t> payload);

/// What a node says of the authors it made for a space, and of the puts closed in it.
struct AuthorsReply {
  Replica::OwnAuthors authors;      ///< Whose they are.
  HeadClock closed_puts;            ///< Per author, its own or another it knows of, the number up to which its puts are closed.
  std::vector<HeadIdentity> heads;  ///< Every head it had accepted, those set aside too, read after the numbers.
};
/// authors_reply: the node's own authors, a count and each, then whether a node id follows and that id; the closed
/// numbers as a clock; the heads, a count and each as an identity.
DAGDA_EXPORT Bytes encode_authors(const AuthorsReply& reply);
/// Throws DecodeError for anything else, a form cut short or trailed included.
DAGDA_EXPORT AuthorsReply decode_authors(std::span<const uint8_t> payload);

// A space other than the one an owner's peers expect adds its id after the form, so
// the first space's payloads carry no byte more than the owner's decoders allow; its
// decoders call finish(), and a space id never goes to them.
DAGDA_EXPORT Bytes with_space(Bytes payload, const std::optional<SpaceId>& space);
// A form's bytes and the id after them. What `decode` refuses whole is taken to end in
// a space id, and refused in turn if the rest is not the form. `Decode` returns the
// form and throws DecodeError for anything else, trailing bytes included.
template <class Decode>
auto addressed(std::span<const uint8_t> payload, const Decode& decode) {
  using Form = decltype(decode(payload));
  struct Addressed {
    Form form;
    std::optional<SpaceId> space;
  };
  try {
    return Addressed{decode(payload), std::nullopt};
  } catch (const DecodeError&) {
    if (payload.size() < sizeof(SpaceId{}.bytes)) throw;
  }
  const auto split = payload.size() - sizeof(SpaceId{}.bytes);
  SpaceId space;
  std::copy(payload.begin() + static_cast<std::ptrdiff_t>(split), payload.end(), space.bytes.begin());
  return Addressed{decode(payload.first(split)), space};
}
// A request with no form of its own: nothing, or the id. Throws DecodeError otherwise.
DAGDA_EXPORT std::optional<SpaceId> space_of_empty(std::span<const uint8_t> payload);

}  // namespace dagda::heads::message
