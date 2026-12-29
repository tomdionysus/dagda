//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
// One source, built in each release line's tree against its own fixtures and its own Dannan:
// it opens a directory another line wrote, takes steps on it, and prints what it found. The
// cross-version cases run it as a child process and judge the lines.
//
//   crossline DIR --line NAME --nodes a,b --copies N --wall MS STEP...
//
//   upgrade          each node's key custody to version 2, before any node starts
//   write N          object N on the first node, claimed by nothing
//   hold N           object N put under a writer's hold that never closes: the run then ends as a
//                    killed process does (the current build only)
//   commit KEY N     KEY names object N, committed on the first node
//   remove KEY       KEY names nothing
//   collect          maintenance on every node until past every wait
//   sweep            maintenance on every node, twice, at the wall as it stands
//   days N           the wall N days on, nothing run
//   report N         whether each node holds object N, and whether a claim there keeps it
//
// MS is the stores' wall, in Unix ms, and must be ahead of the machine's clock: a register's stamp
// goes by that clock, and a commit is refused where a stamp is ahead of the wall.
//
// DAGDA_CROSSLINE_UPGRADES is defined for the current build alone. DAGDA_CROSSLINE_HOST is defined
// for a line whose collector does nothing until a host says what is reachable (0.7.0).
//
// Exit 0: every step was taken. 2: the command is wrong. 3: a node or a step was refused, and
// the last line says which and why.

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef DAGDA_CROSSLINE_HOST
#include "dagda/contract/reachability.h"
#include "dagda/domain/domain.h"
#include "dagda/heads/register_map.h"
#include "dagda/heads/spaces.h"
#endif
#include "dagda/store/object_id.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/stepped_time.h"
#ifdef DAGDA_CROSSLINE_UPGRADES
#include "dannan/crypto/openssl/adapters.h"
#endif

namespace {

using namespace std::chrono_literals;
using dagda::contract::RetentionClass;
using dagda::test::Cluster;
using dagda::test::ClusterNode;
using dagda::test::ClusterNodeOptions;

constexpr auto call_deadline = std::chrono::milliseconds(20000);
const std::string space_name = "test/crossline";

struct Command {
  std::filesystem::path dir;
  std::string line;
  std::vector<std::string> nodes;
  size_t copies = 1;
  uint64_t wall_ms = 0;
  std::vector<std::string> steps;
};

struct Usage : std::runtime_error {
  using std::runtime_error::runtime_error;
};

Command parsed(int argc, char** argv) {
  std::vector<std::string> words(argv + 1, argv + argc);
  if (words.empty()) throw Usage("no directory given");
  Command out;
  out.dir = words[0];
  size_t at = 1;
  for (; at + 1 < words.size() && words[at].starts_with("--"); at += 2) {
    const auto& value = words[at + 1];
    if (words[at] == "--line")
      out.line = value;
    else if (words[at] == "--copies")
      out.copies = std::stoul(value);
    else if (words[at] == "--wall")
      out.wall_ms = std::stoull(value);
    else if (words[at] == "--nodes") {
      std::istringstream in(value);
      for (std::string name; std::getline(in, name, ',');) out.nodes.push_back(name);
    } else
      throw Usage("no such option: " + words[at]);
  }
  out.steps.assign(words.begin() + static_cast<std::ptrdiff_t>(at), words.end());
  if (out.line.empty() || out.nodes.empty() || !out.wall_ms) throw Usage("--line, --nodes and --wall are needed");
  return out;
}

// Each line keeps its own CA: the lines do not read each other's keys.
void ca_files(const Command& command, bool keep) {
  const auto own = command.dir / ("ca-" + command.line);
  std::filesystem::create_directories(own);
  for (const char* name : {"ca.key", "ca.pem"}) {
    const auto shared = command.dir / name;
    if (keep)
      std::filesystem::copy_file(shared, own / name, std::filesystem::copy_options::overwrite_existing);
    else {
      std::filesystem::remove(shared);
      if (std::filesystem::exists(own / name)) std::filesystem::copy_file(own / name, shared);
    }
  }
}

#ifdef DAGDA_CROSSLINE_HOST
// What a host of one register space answers: the objects its registers name, and its head's clock
// for the release while one head stands. It has no CONTROL epoch, so no CONTROL object goes.
class SpaceHost final : public dagda::contract::ReachabilityProvider {
 public:
  SpaceHost(dagda::heads::Space& space, dannan::contract::HlcClock& clock) : _space(space), _map(options_over(clock)) {}

  uint64_t generation() override { return _space.current_generation(); }
  uint64_t known_generation() override { return generation(); }
  dagda::contract::Reachability inventory(const std::function<void()>& pause) override {
    const auto view = _space.local();
    auto out = named_by(view, pause);
    out.generation = view.generation;
    return out;
  }
  std::optional<dagda::contract::Hash256> release_head() override {
    const auto usable = _space.heads().usable;
    if (usable.size() != 1) return std::nullopt;
    return usable.front().hash;
  }
  dagda::contract::Reachability release(const dagda::contract::Hash256& head) override {
    for (const auto& usable : _space.heads().usable) {
      if (usable.hash != head) continue;
      const auto view = _space.view_of(usable);
      auto out = named_by(view, {});
      out.head = head;
      out.clock = _space.fields(view).clock;
      return out;
    }
    throw std::runtime_error("the head to release against is no longer held");
  }
  std::optional<dagda::contract::ControlEpoch> control_epoch() override { return std::nullopt; }
  bool within_control_epoch(uint64_t, const std::function<void()>&) override { return false; }
  void collect_garbage(const dagda::contract::GarbageCollection&) override {}

 private:
  static dagda::heads::RegisterOptions options_over(dannan::contract::HlcClock& clock) {
    auto options = dagda::Context::Registers::defaults();
    options.hlc = &clock;
    return options;
  }
  dagda::contract::Reachability named_by(const dagda::heads::SpaceView& view, const std::function<void()>& pause) const {
    dagda::contract::Reachability out;
    out.data = _map.named_objects(view, *_space.reader(), pause);
    out.complete = true;
    return out;
  }

  dagda::heads::Space& _space;
  const dagda::heads::RegisterMap _map;
};
#endif

class Run {
 public:
  explicit Run(const Command& command) : _command(command), _wall(command.wall_ms), _cluster(command.dir, 1500ms) {
    ClusterNodeOptions options;
    options.wall = &_wall;
    options.store.replication = command.copies;
    options.store.write_copies = command.copies;
    for (const auto& name : command.nodes) _cluster.add(name, options);
  }

#ifdef DAGDA_CROSSLINE_HOST
  ~Run() {
    if (_hosts.empty()) return;
    for (auto& node : _cluster.nodes()) node->dagda_node().unregister_reachability(_domain);
  }
#endif

  void take() {
    for (size_t at = 0; at < _command.steps.size();) {
      const auto step = _command.steps[at++];
      const auto word = [&] {
        if (at == _command.steps.size()) throw Usage(step + " needs another word");
        return _command.steps[at++];
      };
      if (step == "upgrade") {
        upgrade();
        continue;
      }
      started();
      if (step == "write")
        write(std::stoull(word()));
      else if (step == "hold")
        hold(std::stoull(word()));
      else if (step == "commit") {
        const auto key = word();
        const auto id = id_of(std::stoull(word()));
        commit(dagda::heads::RegisterOp::put(key, {1}, {id}));
      } else if (step == "remove")
        commit(dagda::heads::RegisterOp::remove(word()));
      else if (step == "collect")
        collect();
      else if (step == "sweep")
        sweep();
      else if (step == "days")
        _wall.advance(24h * static_cast<int64_t>(std::stoull(word())));
      else if (step == "report")
        report(std::stoull(word()));
      else
        throw Usage("no such step: " + step);
    }
    // A run of no steps still opens the nodes: whether they open is the question then.
    if (_command.steps.empty()) started();
    std::cout << "wall " << _wall.unix_ms() << std::endl;
#ifdef DAGDA_CROSSLINE_UPGRADES
    // A writer killed with its put open: nothing here closes the number or the node.
    if (!_holds.empty()) std::_Exit(0);
#endif
  }

 private:
  static dagda::store::ObjectId id_of(uint64_t n) { return dagda::store::object_id(dagda::test::numbered(n)); }

  void upgrade() {
#ifdef DAGDA_CROSSLINE_UPGRADES
    const dannan::crypto::openssl::EvpHkdf kdf{dannan::crypto::algorithm::sha256};
    const dannan::crypto::openssl::EvpAead seal{dannan::crypto::algorithm::aes_256_gcm};
    for (const auto& name : _command.nodes)
      (void)dannan::identity::KeyCustody::upgrade(_cluster.ports().files(), _command.dir / name / "node", Cluster::custody_source(), _cluster.crypto().dannan(),
                                                  dannan::identity::CustodyV1{kdf, seal});
    std::cout << "upgraded\n";
#else
    throw Usage("this line has no custody to upgrade to");
#endif
  }

  // Every node up and agreed, the space open on each. Once.
  void started() {
    if (_started) return;
    for (auto& node : _cluster.nodes()) {
      try {
        node->start();
      } catch (const std::exception& error) {
        throw std::runtime_error("open " + node->name() + ": " + error.what());
      }
    }
    if (!_cluster.converged()) throw std::runtime_error("the nodes did not agree on who is there");
    for (auto& node : _cluster.nodes()) {
      const auto opened = node->api().registers().open(space_name, dagda::Context::Registers::defaults(), call_deadline);
      if (!opened.opened) throw std::runtime_error("space on " + node->name() + ": " + opened.why);
      _space = opened.space;
    }
    for (auto& node : _cluster.nodes()) {
      const auto read = node->api().heads().read(_space, dagda::HeadRead::converged, call_deadline);
      if (!read.finished) throw std::runtime_error("read on " + node->name() + ": " + read.why);
    }
#ifdef DAGDA_CROSSLINE_HOST
    for (auto& node : _cluster.nodes()) {
      auto* space = node->dagda_node().spaces()->find(_space);
      if (!space) throw std::runtime_error("space on " + node->name() + ": not open");
      _hosts.push_back(std::make_unique<SpaceHost>(*space, node->context().hlc()));
      node->dagda_node().register_reachability(_domain, *_hosts.back());
    }
#endif
    _started = true;
    std::cout << "opened\n";
  }

  void write(uint64_t n) {
    const auto evidence = _cluster[0].api().objects().write(dagda::test::numbered(n), {}, call_deadline);
    if (evidence.lost) throw std::runtime_error("write " + std::to_string(n) + ": lost");
  }

  void hold(uint64_t n) {
#ifdef DAGDA_CROSSLINE_UPGRADES
    const auto view = _cluster[0].api().heads().current(_space).view;
    if (!view) throw std::runtime_error("hold " + std::to_string(n) + ": no head here");
    auto opened = _cluster[0].api().heads().hold(_space, *view);
    if (!opened.hold) throw std::runtime_error("hold " + std::to_string(n) + ": " + opened.why);
    _holds.push_back(opened.hold);
    const auto evidence = _cluster[0].api().objects().write(*opened.hold, dagda::test::numbered(n), {}, call_deadline);
    if (evidence.lost) throw std::runtime_error("hold " + std::to_string(n) + ": lost");
#else
    throw Usage("this line has no holds: hold " + std::to_string(n));
#endif
  }

  void commit(dagda::heads::RegisterOp op) {
    const auto key = op.key;
    const auto evidence = _cluster[0].api().registers().commit(_space, {std::move(op)}, call_deadline);
    if (!evidence.mutation.finished) throw std::runtime_error("commit " + key + ": " + evidence.mutation.why);
  }

  void sweep() {
    for (int pass = 0; pass < 2; ++pass)
      for (auto& node : _cluster.nodes()) {
        const auto report = node->run_maintenance_once();
        if (!report.gc) throw std::runtime_error("collect on " + node->name() + ": " + report.gc_skipped);
      }
  }
  // Past the 30 days every line waits, collecting on the way.
  void collect() {
    sweep();
    for (int step = 0; step < 4; ++step) {
      _wall.advance(24h * 11);
      sweep();
    }
  }

  void report(uint64_t n) {
    const auto id = id_of(n);
    for (auto& node : _cluster.nodes())
      std::cout << "object " << n << " " << node->name() << (node->data().has(id) ? " held" : " gone")
                << (node->claims().retained(RetentionClass::data, id) ? " claimed" : " unclaimed") << "\n";
  }

  const Command& _command;
  dannan::test::SteppedWall _wall;
  Cluster _cluster;
  dagda::heads::SpaceId _space{};
  bool _started = false;
#ifdef DAGDA_CROSSLINE_HOST
  static constexpr auto _domain = dagda::domain::domain_v1;
  std::vector<std::unique_ptr<SpaceHost>> _hosts;
#endif
#ifdef DAGDA_CROSSLINE_UPGRADES
  std::vector<std::shared_ptr<dagda::heads::OperationHold>> _holds;
#endif
};

}  // namespace

int main(int argc, char** argv) {
  try {
    const auto command = parsed(argc, argv);
    ca_files(command, false);
    Run run(command);
    ca_files(command, true);
    run.take();
    return 0;
  } catch (const Usage& error) {
    std::cout << "usage: " << error.what() << "\n";
    return 2;
  } catch (const std::exception& error) {
    std::cout << "refused " << error.what() << "\n";
    return 3;
  }
}
