//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/put_numbers.h"

#include <algorithm>

namespace dagda::heads {

using dannan::contract::Lock;

void PutNumbers::resume(const NodeId& author, uint64_t given) {
  if (given == 0) return;
  Lock lock(_mutex);
  auto& known = _authors[author];
  known.given = std::max(known.given, given);
}

uint64_t PutNumbers::given(const NodeId& author) const {
  Lock lock(_mutex);
  const auto found = _authors.find(author);
  return found == _authors.end() ? 0 : found->second.given;
}

void PutNumbers::open(const PutNumber& put) {
  Lock lock(_mutex);
  auto& known = _authors[put.author];
  known.open.insert(put.number);
  known.given = std::max(known.given, put.number);
}

void PutNumbers::close(const PutNumber& put) noexcept {
  Lock lock(_mutex);
  const auto found = _authors.find(put.author);
  if (found == _authors.end()) return;
  found->second.open.erase(put.number);
  if (found->second.forgotten && found->second.open.empty()) _authors.erase(found);
}

void PutNumbers::leave(const NodeId& author) {
  Lock lock(_mutex);
  if (const auto found = _authors.find(author); found != _authors.end()) found->second.left = true;
}

void PutNumbers::forget(const NodeId& author) {
  Lock lock(_mutex);
  const auto found = _authors.find(author);
  if (found == _authors.end()) return;
  found->second.forgotten = true;
  if (found->second.open.empty()) _authors.erase(found);
}

HeadClock PutNumbers::closed(const std::optional<PutNumber>& besides) const {
  Lock lock(_mutex);
  HeadClock out;
  for (const auto& [author, known] : _authors) {
    auto lowest = known.open.begin();
    if (lowest != known.open.end() && besides && *besides == PutNumber{author, *lowest}) ++lowest;
    const auto upto = lowest != known.open.end() ? *lowest - 1 : known.left ? every : known.given;
    if (upto != 0) out.emplace(author, upto);
  }
  return out;
}

}  // namespace dagda::heads
