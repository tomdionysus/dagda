//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/lease/keeper.h"

#include <boost/asio/post.hpp>
#include <type_traits>
#include <utility>

#include "dagda/lease/lease_table.h"

namespace dagda::lease {

using dannan::contract::Lock;
using std::chrono::duration_cast;
using std::chrono::milliseconds;

namespace {

std::string describe(const Lease& lease) { return dannan::identity::to_string(lease.holder) + " at epoch " + std::to_string(lease.epoch); }

std::string ms(milliseconds value) { return std::to_string(value.count()) + " ms"; }

// Why a lease's scope and name cannot be written, or empty when they can (Epona's L5). The record's
// key is the scope, a NUL and the name, so a scope holding a NUL would alias another lease.
std::string invalid_name(const std::string& scope, const std::string& name) {
  if (name.empty()) return "a lease name is never empty";
  if (scope.find('\0') != std::string::npos) return "a lease scope never holds a NUL byte";
  if (scope.size() + 1 + name.size() > max_lease_name) {
    return "the lease's scope and name take " + std::to_string(scope.size() + 1 + name.size()) + " bytes, past " + std::to_string(max_lease_name);
  }
  return {};
}

template <class Out, class Done>
bool refuse_invalid(const std::string& scope, const std::string& name, const boost::asio::any_io_executor& executor, Done& done) {
  auto why = invalid_name(scope, name);
  if (why.empty()) return false;
  Out out;
  if constexpr (std::is_same_v<Out, Acquisition>) out.outcome = Acquisition::Outcome::failed;
  out.settled = Settled::invalid;
  out.why = "not written: " + std::move(why);
  boost::asio::post(executor, [done = std::move(done), out = std::move(out)]() mutable { done(std::move(out)); });
  return true;
}

}  // namespace

const char* settled_name(Settled settled) noexcept {
  switch (settled) {
    case Settled::may_land:
      return "may_land";
    case Settled::finished:
      return "finished";
    case Settled::short_of_majority:
      return "short_of_majority";
    case Settled::refused:
      return "refused";
    case Settled::invalid:
      return "invalid";
  }
  return "unknown";
}

const char* outcome_name(Acquisition::Outcome outcome) noexcept {
  switch (outcome) {
    case Acquisition::Outcome::held:
      return "held";
    case Acquisition::Outcome::taken:
      return "taken";
    case Acquisition::Outcome::held_elsewhere:
      return "held_elsewhere";
    case Acquisition::Outcome::waiting:
      return "waiting";
    case Acquisition::Outcome::lost:
      return "lost";
    case Acquisition::Outcome::failed:
      return "failed";
  }
  return "failed";
}

LeaseKeeper::LeaseKeeper(const Membership& membership, const dannan::contract::TimeSource& time, const dannan::contract::WallClock& wall, LeaseOptions options)
    : _membership(membership), _time(time), _wall(wall), _options(options), _self(membership.self()) {}

Decision LeaseKeeper::decide(const std::string& name, const std::optional<Lease>& current, size_t rank, std::optional<milliseconds> absence) {
  if (!current) return takeable(name, current, rank, "no holder");
  if (released(*current)) return takeable(name, current, rank, "released at epoch " + std::to_string(current->epoch));
  if (current->holder == _self) {
    forget(name);
    return {Decision::Kind::held_here, std::nullopt, "held here at epoch " + std::to_string(current->epoch)};
  }
  const auto absent = _membership.absent_since(current->holder);
  if (!absent) {
    forget(name);
    return {Decision::Kind::held_elsewhere, std::nullopt, "held by member " + describe(*current)};
  }
  const auto away = duration_cast<milliseconds>(_time.now() - *absent);
  const auto window = absence.value_or(_options.absence);
  if (away < window) {
    forget(name);
    return {Decision::Kind::held_elsewhere, std::nullopt, "held by " + describe(*current) + ", absent " + ms(away) + " of " + ms(window)};
  }
  return takeable(name, current, rank, "holder " + describe(*current) + " absent " + ms(away));
}

Decision LeaseKeeper::vacant(const std::string& name, const std::optional<Lease>& current, size_t rank) {
  return takeable(name, current, rank, "vacant by the owner's word");
}

Decision LeaseKeeper::takeable(const std::string& name, const std::optional<Lease>& current, size_t rank, std::string why) {
  const auto now = _time.now();
  {
    Lock lock(_mutex);
    const auto since = _takeable_since.try_emplace(name, now).first->second;
    const auto wait = _options.rank_step * static_cast<milliseconds::rep>(rank);
    if (now - since < wait) {
      return {Decision::Kind::waiting, std::nullopt,
              std::move(why) + "; rank " + std::to_string(rank) + " waits " + ms(wait) + ", " + ms(duration_cast<milliseconds>(now - since)) + " passed"};
    }
    _takeable_since.erase(name);
  }
  return {Decision::Kind::take, next(current), std::move(why)};
}

void LeaseKeeper::forget(const std::string& name) {
  Lock lock(_mutex);
  _takeable_since.erase(name);
}

Standing LeaseKeeper::standing(const Lease& mine, const std::optional<Lease>& current) const {
  if (!current) return {false, current, "no record"};
  // Only the lease itself stands: a lease that ended does not stand again when this node takes
  // the name back at a later epoch, and one this node was never given stands nowhere.
  if (mine.holder != _self) return {false, current, "not a lease this node was given"};
  if (*current == mine) return {true, current, "held here at epoch " + std::to_string(current->epoch)};
  return {false, current, "superseded by " + describe(*current)};
}

Lease LeaseKeeper::next(const std::optional<Lease>& current) const { return Lease{_self, current ? current->epoch + 1 : 1, _wall.unix_ms()}; }

void LeaseKeeper::acquire(LeaseRecords& records, const std::string& scope, const std::string& name, std::chrono::milliseconds deadline,
                          boost::asio::any_io_executor executor, Done done, size_t rank, std::optional<milliseconds> absence) {
  if (refuse_invalid<Acquisition>(scope, name, executor, done)) return;
  // Rank waits are kept per lease: the scope and name, apart.
  const auto key = scope + std::string(1, '\0') + name;
  // The record held here starts the acquire and never decides a write: a claim is written only on
  // the join's view compared with a majority. Read with no refresh, which would queue a converged
  // read on the spaces' one worker ahead of the claim and spend its time point (2026-12-13).
  const auto current = records.read_held(scope, name);
  claim(records, scope, name, current, decide(key, current, rank, absence), deadline, std::move(executor), std::move(done));
}

void LeaseKeeper::take_over(LeaseRecords& records, const std::string& scope, const std::string& name, std::chrono::milliseconds deadline,
                            boost::asio::any_io_executor executor, Done done) {
  if (refuse_invalid<Acquisition>(scope, name, executor, done)) return;
  const auto key = scope + std::string(1, '\0') + name;
  // As acquire(): the record held here starts the take-over, the join's majority view decides it.
  const auto current = records.read_held(scope, name);
  auto decision = current && current->holder == _self
                      ? Decision{Decision::Kind::held_here, std::nullopt, "held here at epoch " + std::to_string(current->epoch)}
                      : vacant(key, current);
  claim(records, scope, name, current, std::move(decision), deadline, std::move(executor), std::move(done));
}

void LeaseKeeper::release(LeaseRecords& records, const std::string& scope, const std::string& name, const Lease& mine, std::chrono::milliseconds deadline,
                          boost::asio::any_io_executor executor, Released done) {
  if (refuse_invalid<Release>(scope, name, executor, done)) return;
  // As acquire(): the record held here starts the release; the join folds with the converged view
  // before it writes, and a refresh queued now would only stand ahead of that read.
  const auto current = records.read_held(scope, name);
  const auto stands = standing(mine, current);
  if (!stands.holds) {
    Release out;
    out.lease = current;
    out.settled = Settled::finished;
    out.why = "not this node's to release: " + stands.why;
    out.from_held_record = true;
    out.record_age = records.held_age();
    boost::asio::post(executor, [done = std::move(done), out = std::move(out)]() mutable { done(std::move(out)); });
    return;
  }
  const Lease proposed{NodeId{}, current->epoch + 1, _wall.unix_ms()};
  records.join(scope, name, proposed, deadline, executor, [proposed, done = std::move(done)](LeaseRecords::Joined joined) {
    Release out;
    out.lease = joined.standing;
    out.proposed = proposed;
    out.settled = joined.failure.empty() ? Settled::finished : joined.failed_as;
    if (!joined.failure.empty()) {
      out.why = "not written: " + joined.failure;
    } else if (joined.standing && released(*joined.standing) && joined.standing->epoch == proposed.epoch) {
      out.released = true;
      out.why = "released at epoch " + std::to_string(proposed.epoch);
    } else {
      out.why = joined.standing ? "stands for " + describe(*joined.standing) : std::string("no record stands");
    }
    done(std::move(out));
  });
}

void LeaseKeeper::claim(LeaseRecords& records, const std::string& scope, const std::string& name, const std::optional<Lease>& current, Decision decision,
                        std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done) {
  if (decision.kind != Decision::Kind::take) {
    Acquisition out;
    out.lease = current;
    out.why = std::move(decision.why);
    out.from_held_record = true;
    out.record_age = records.held_age();
    out.settled = Settled::finished;
    out.outcome = decision.kind == Decision::Kind::held_here ? Acquisition::Outcome::held
                  : decision.kind == Decision::Kind::waiting ? Acquisition::Outcome::waiting
                                                             : Acquisition::Outcome::held_elsewhere;
    boost::asio::post(executor, [done = std::move(done), out = std::move(out)]() mutable { done(std::move(out)); });
    return;
  }
  const auto proposed = *decision.proposed;
  records.join(scope, name, proposed, deadline, executor,
               [self = _self, proposed, why = std::move(decision.why), done = std::move(done)](LeaseRecords::Joined joined) {
                 Acquisition out;
                 out.lease = joined.standing;
                 out.proposed = proposed;
                 out.settled = joined.failure.empty() ? Settled::finished : joined.failed_as;
                 if (!joined.failure.empty()) {
                   out.outcome = Acquisition::Outcome::failed;
                   out.why = why + "; not written: " + joined.failure;
                 } else if (joined.standing && joined.standing->holder == self && joined.standing->epoch >= proposed.epoch) {
                   out.outcome = Acquisition::Outcome::taken;
                   out.why = why + "; taken at epoch " + std::to_string(joined.standing->epoch);
                 } else {
                   out.outcome = Acquisition::Outcome::lost;
                   out.why = why + "; " + (joined.standing ? "stands for " + describe(*joined.standing) : std::string("no record stands"));
                 }
                 done(std::move(out));
               });
}

}  // namespace dagda::lease
