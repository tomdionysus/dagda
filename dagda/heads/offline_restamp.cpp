//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/offline_restamp.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "dagda/heads/control_node_store.h"
#include "dagda/heads/register_map.h"
#include "dagda/heads/replica.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/ledger/retention.h"
#include "dagda/store/control_objects.h"
#include "dagda/store/control_store.h"
#include "dagda/store/local_store.h"
#include "dagda/store/state_layout.h"
#include "dannan/encoding/base.h"

namespace dagda::heads {

namespace {

std::string head_hex(const Hash256& hash) { return dannan::encoding::hex(hash.bytes); }

// Offline there is no peer to fetch from: a tree node this node lacks fails the walk that wanted it.
class NoPeers final : public store::ControlObjectSource {
 public:
  bool ensure_control_local(const ObjectId&) override { return false; }
};

// The space opened as a stopped node holds it: both locks, the layout checked, the control
// store, and the replica. Members in the order they are made, so they are destroyed in reverse.
class Opened {
 public:
  Opened(const OfflineRestampTarget& target, const OfflineRestampKeys& keys, OfflineRestampPorts& ports)
      : _state_lock(lock(existing(target.state), ports.files)),
        _layout((store::open_state_layout(target.state, store::SealingScheme::v19(target.domain), ports.files), true)),
        _control_lock(lock(store::control_store_path(target.state, control_options(target)), ports.files)),
        _map(RegisterOptions{}, ports.wall, ports.time),
        _spec(_map.spec(target.space)),
        _id(space_id(target.domain, target.space)) {
    const auto directory = space_directory(target.state, _id);
    if (std::error_code ec; !std::filesystem::is_directory(directory, ec))
      throw OfflineRestampRefused("this state holds no space " + target.space + " in its domain (no " + directory.string() + ")");
    _control = store::open_control_store(
        target.state, control_options(target), keys.content, keys.node_local,
        store::LocalStore::Services{ports.threads, ports.observations, ports.progress, ports.logger, ports.time, ports.wall, ports.files, ports.store_files});
    ReplicaOptions options;
    options.directory = directory;
    options.content_key = keys.content;
    options.local_key = keys.node_local;
    options.magics = _spec.magics;
    options.aad = replica_aad(target.domain, _id);
    options.codec = _spec.codec;
    // A stopped node's genesis is authority only where it founded the space: never offline.
    options.accept_pristine_genesis_authority = false;
    auto& control = *_control;
    auto& source = _source;
    options.tree_store = [&control, &source] { return std::make_unique<ControlTreeNodeStore>(ControlTreeNodeStore::for_replay(control, source)); };
    options.time = &ports.time;
    options.wall = &ports.wall;
    options.files = &ports.files;
    options.logger = ports.logger;
    _replica = std::make_unique<Replica>(std::move(options));

    if (_replica->recovery_required())
      throw OfflineRestampRefused("space " + target.space + " is marked for recovery from its peers: start the node, let it recover, and stop it again");
    const auto heads = _replica->usable_heads();
    if (heads.size() != 1)
      throw OfflineRestampRefused("space " + target.space + " holds " + std::to_string(heads.size()) +
                                  " heads here: the node had not converged; start it until it holds one, and stop it again");
    _head = heads.front();
    _state = _spec.codec->decode_full(_head.payload);
    const auto& head = RegisterMap::head_of(_state);
    if (head.floor == 0) throw OfflineRestampRefused("space " + target.space + " is at genesis: there is nothing to restamp");
    if (head.form.stamp != StampKind::hlc)
      throw OfflineRestampRefused("space " + target.space + " is not an hlc register space: its stamps are counts, never ahead of time");
  }

  const Record& head() const noexcept { return _head; }
  const State& state() const noexcept { return _state; }
  const RegisterMap& map() const noexcept { return _map; }
  const SpaceSpec& spec() const noexcept { return _spec; }
  Replica& replica() noexcept { return *_replica; }
  ControlTreeNodeStore reader() { return ControlTreeNodeStore::for_reading(*_control, _source); }
  ControlTreeNodeStore writer() { return ControlTreeNodeStore::for_commit(*_control, _source); }

 private:
  static std::unique_ptr<store::StorageLock> lock(const std::filesystem::path& root, dannan::storage::FileSystem& files) {
    try {
      return std::make_unique<store::StorageLock>(root, files);
    } catch (const std::exception& error) {
      throw OfflineRestampRefused(root.string() + " is in use (a running node, or another tool, holds it): stop the node first (" + error.what() + ")");
    }
  }
  // The lock and the layout would each make a missing directory: a mistyped --state is refused first.
  static const std::filesystem::path& existing(const std::filesystem::path& state) {
    if (std::error_code ec; !std::filesystem::is_directory(state, ec))
      throw OfflineRestampRefused("no state directory " + state.string() + ": --state is the stopped node's Dagda state directory");
    return state;
  }
  static store::ControlStoreOptions control_options(const OfflineRestampTarget& target) {
    store::ControlStoreOptions options;
    options.path = target.control;
    options.sealing = store::SealingScheme::v19(target.domain);
    return options;
  }

  std::unique_ptr<store::StorageLock> _state_lock;
  bool _layout;
  std::unique_ptr<store::StorageLock> _control_lock;
  RegisterMap _map;
  SpaceSpec _spec;
  SpaceId _id;
  NoPeers _source;
  std::unique_ptr<store::LocalStore> _control;
  std::unique_ptr<Replica> _replica;
  Record _head;
  State _state;
};

uint64_t ms_of(uint64_t stamp) { return stamp >> 16; }

}  // namespace

std::string OfflineRestampView::line() const {
  const auto past = highest_ms > wall_ms ? highest_ms - wall_ms : 0;
  return "head " + head_hex(head) + " generation " + std::to_string(generation) + " highest_ms " + std::to_string(highest_ms) + " wall_ms " +
         std::to_string(wall_ms) + " ahead_ms " + std::to_string(past) + " registers_ahead " + std::to_string(ahead);
}

std::string OfflineRestampResult::line() const {
  if (!written)
    return "head " + head_hex(head) + " generation " + std::to_string(generation) + " is already the restamp of " + head_hex(rewrote) + ": nothing written";
  return "rewrote " + head_hex(rewrote) + " as head " + head_hex(head) + " generation " + std::to_string(generation) + ": " + std::to_string(restamped) +
         " registers restamped, " + std::to_string(kept) + " kept, highest_ms " + std::to_string(highest_ms);
}

OfflineRestampView offline_restamp_view(const OfflineRestampTarget& target, const OfflineRestampKeys& keys, OfflineRestampPorts ports) {
  Opened opened(target, keys, ports);
  OfflineRestampView view;
  view.head = opened.head().hash;
  view.generation = opened.head().generation + 1;
  view.wall_ms = ports.wall.unix_ms();
  auto reader = opened.reader();
  const auto past = opened.map().stamps_past(opened.state(), view.wall_ms, reader);
  view.highest_ms = ms_of(past.highest);
  view.ahead = past.registers;
  return view;
}

OfflineRestampResult offline_restamp(const OfflineRestampTarget& target, const OfflineRestampKeys& keys, OfflineRestampPorts ports, const Hash256& head,
                                     uint64_t at_ms) {
  Opened opened(target, keys, ports);
  const auto& stored = opened.head();
  OfflineRestampResult out;
  out.rewrote = head;
  if (stored.hash != head) {
    // Run again after it wrote: the stored head is the restamp asked for, on `head`.
    const auto& now = RegisterMap::head_of(opened.state());
    if (stored.previous == head && now.restamp == RegisterRestamp{head, at_ms}) {
      out.head = stored.hash;
      out.generation = stored.generation;
      out.highest_ms = ms_of(now.lamport);
      return out;
    }
    throw OfflineRestampRefused("--head " + head_hex(head) + " is not the head stored here, " + head_hex(stored.hash) +
                                ": the holders had not converged, or the id was mistyped; compare each holder's --print");
  }

  // The new tree's nodes go to the control store as a commit's do, on this node alone; a node
  // the walk lacks fails it here, before anything is committed.
  auto writer = opened.writer();
  RegisterRestampOutcome rewritten;
  try {
    rewritten = opened.map().restamp(opened.state(), head, at_ms, ports.wall.unix_ms(), writer);
  } catch (const RegisterRestampRefused& error) {
    throw OfflineRestampRefused(error.what());
  }
  const auto& before = RegisterMap::head_of(opened.state());
  const auto& after = RegisterMap::head_of(rewritten.state);

  Record record;
  record.generation = stored.generation + 1;
  record.previous = stored.hash;
  Bytes payload = opened.spec().codec->encode_full(rewritten.state);
  record.closed_puts = stored.closed_puts;
  record.hash = record_hash(record.generation, record.previous, payload, record.closed_puts);
  record.payload = std::move(payload);

  // Claimed before it is a head, as a commit's are (Space::claim), under the restamp's dot: the
  // clock entry it raised, the same on every holder.
  const Dot dot{RegisterMap::restamp_author(), after.clock.at(RegisterMap::restamp_author())};
  std::vector<ObjectId> introduced;
  auto reader = opened.reader();
  opened.spec().tree->collect_changes(before.root, *after.root, reader, introduced);
  std::sort(introduced.begin(), introduced.end());
  introduced.erase(std::unique(introduced.begin(), introduced.end()), introduced.end());
  {
    ledger::RetentionStore claims(target.state, keys.node_local, ports.logger, ports.files);
    if (!introduced.empty()) claims.retain_batch(contract::RetentionClass::control, introduced, contract::RetentionDot{dot.author, dot.sequence});
  }

  // Its author is the tool's, not this node's, so it is accepted as a peer's commit is, held here.
  auto& replica = opened.replica();
  if (!replica.store_commit(record)) throw std::runtime_error("the restamp commit could not be stored in space " + target.space);
  Acceptance acceptance;
  acceptance.generation = record.generation;
  acceptance.hash = record.hash;
  acceptance.required = 1;
  acceptance.replicas = {target.self};
  if (!replica.accept_commit(acceptance)) throw std::runtime_error("the restamp commit could not be accepted in space " + target.space);

  out.head = record.hash;
  out.generation = record.generation;
  out.kept = rewritten.kept;
  out.restamped = rewritten.restamped;
  out.highest_ms = ms_of(rewritten.highest_after);
  out.written = true;
  return out;
}

std::string offline_restamp_ceiling_report(std::optional<uint64_t> ceiling_ms, bool sealed, uint64_t wall_ms, std::chrono::milliseconds max_ahead) {
  if (!ceiling_ms) {
    if (sealed)
      return "this node's clock ceiling is sealed in its key custody: read it with `dannan-custody ceiling` before starting the node; if it is more than " +
             std::to_string(max_ahead.count()) +
             " ms past the wall, this node's commits stay refused until the wall passes it, or until it rejoins under a new identity";
    return "this node has no clock ceiling recorded: nothing holds its clock ahead";
  }
  const auto bound = wall_ms + static_cast<uint64_t>(max_ahead.count());
  if (*ceiling_ms <= bound)
    return "this node's clock ceiling " + std::to_string(*ceiling_ms) + " is within " + std::to_string(max_ahead.count()) + " ms of the wall " +
           std::to_string(wall_ms);
  return "this node's clock ceiling " + std::to_string(*ceiling_ms) + " is " + std::to_string(*ceiling_ms - wall_ms) + " ms past the wall " +
         std::to_string(wall_ms) + ": its commits stay refused until the wall reaches " +
         std::to_string(*ceiling_ms - static_cast<uint64_t>(max_ahead.count())) +
         " (Unix ms), or until it rejoins under a new identity and takes the space from its peers";
}

}  // namespace dagda::heads
