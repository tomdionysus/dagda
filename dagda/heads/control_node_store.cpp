//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/control_node_store.h"

#include <stdexcept>

namespace dagda::heads {

ObjectId ControlTreeNodeStore::put(std::span<const uint8_t> node) {
  if (_mode == Mode::read) throw std::logic_error("tree node store opened for reading cannot write a node");
  const auto id = store::object_id(node);
  if (_mode == Mode::replay) {
    if (!_control.put(id, node)) throw std::runtime_error("tree node could not be written locally during replay: " + store::to_string(id));
    _written.push_back(id);
    return id;
  }
  // A node already held is immutable by content address, so it is not written again but
  // made young, as a write makes it: old, it could be collected from under the new root. A new one is
  // written here and nowhere else: a commit asks no peer. The peers get it from the
  // replicator's claims, or build it themselves from the commit's delta.
  // Held before it is asked for, so no sweep takes it between here and the commit's claim. One a
  // delete has marked is going, whatever `has` says: written again, which renews its age.
  const bool going = _hold && !_hold->add(std::span<const ObjectId>(&id, 1)).empty();
  if (!going && _control.touch(id)) {
    _found.push_back(id);
    return id;
  }
  if (!_control.put(id, node)) throw std::runtime_error("tree node could not be written locally: " + store::to_string(id));
  _written.push_back(id);
  return id;
}

std::optional<ObjectId> ControlTreeNodeStore::lost() const {
  if (_mode != Mode::commit) return std::nullopt;
  for (const auto* ids : {&_written, &_found})
    for (const auto& id : *ids)
      if (!_control.has(id)) return id;
  return std::nullopt;
}

std::optional<Bytes> ControlTreeNodeStore::get(const ObjectId& id) const {
  if (auto local = _control.get(id)) return local;
  if (!_source.ensure_control_local(id)) return std::nullopt;
  return _control.get(id);
}

ObjectId LocalTreeNodeStore::put(std::span<const uint8_t> node) {
  const auto id = store::object_id(node);
  if (!_control.put(id, node)) throw std::runtime_error("tree node could not be written: " + store::to_string(id));
  _written.push_back(id);
  _bytes_written += node.size();
  return id;
}

std::optional<Bytes> LocalTreeNodeStore::get(const ObjectId& id) const { return _control.get(id); }

}  // namespace dagda::heads
