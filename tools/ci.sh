#!/bin/sh
#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# One step of GitHub CI, on Debian 13 as the nodes have it. Dannan comes from its
# public repository at the tag Dagda pins (DANNAN_TAG), built and installed into
# a prefix of its own, library only, under the same compiler and sanitizer as the
# step: DANNAN_SANITIZE, Dannan's one switch, which Dagda honours by the same name.
# Macha's fixtures are not on GitHub and never go there, so the cases that read them skip on
# GitHub. The Pi gate of record copies them over and sets DAGDA_MACHA_FIXTURES, and then any
# skip fails the step. The three permission cases run a second time as nobody when the suite
# ran as root (unprivileged(), below), on GitHub and the Pis alike. Coverage leaves them out.
#
#   tools/ci.sh check     the header block on every source file, and clang-format
#   tools/ci.sh release   GCC Release, warnings as errors, the whole suite
#   tools/ci.sh asan      GCC with ASan and UBSan, the whole suite
#   tools/ci.sh tsan      clang with TSan, Dannan under TSan too, the whole suite
#   tools/ci.sh coverage  GCC Debug with --coverage, the whole suite, lcov over
#                         dagda/ less its tests, to build-ci/coverage.info
#   tools/ci.sh tidy      clang-tidy's bugprone-use-after-move over every compiled
#                         file, library, tests and tools; any finding fails
#   tools/ci.sh docs      the API reference and guides by Doxygen, warnings as errors: an
#                         undocumented public declaration in a gated header fails it
#
# The gates of record still run on the Pi cluster (CLAUDE.md, "Tests"); this is
# the public build's check.
set -eu

STEP=${1:?usage: tools/ci.sh check|release|asan|tsan|coverage|tidy|docs}
DANNAN_TAG=${DANNAN_TAG:-0.14.0}
JOBS=${JOBS:-$(nproc)}
ROOT=$(pwd)
WORK=$ROOT/build-ci

# With DANNAN_PACKAGED set to a version, the step uses that libdannan-dev, installed already (the
# hosted jobs, from tomcully.com's apt), and builds no Dannan. A sanitizer step still builds its
# own, since the package is not instrumented.
dannan() { # build type, then extra cmake arguments
  type=$1
  shift
  if [ -n "${DANNAN_PACKAGED:-}" ] && [ $# = 0 ]; then
    installed=$(dpkg-query -W -f '${Version}' libdannan-dev) || { echo "libdannan-dev is not installed" >&2; exit 1; }
    [ "$installed" = "$DANNAN_PACKAGED" ] || { echo "libdannan-dev is $installed, not $DANNAN_PACKAGED" >&2; exit 1; }
    rm -rf "$WORK/dannan"
    return 0
  fi
  rm -rf "$WORK/dannan-src" "$WORK/dannan-build"
  git clone --quiet --depth 1 --branch "$DANNAN_TAG" https://github.com/tomdionysus/dannan.git "$WORK/dannan-src"
  # The stack's Boost, the version that Dannan pins, by Dannan's own step: installed unless it is already
  # (dannan-boost<major.minor>-dev, under /opt/dannan; root or sudo).
  "$WORK/dannan-src/tools/ci.sh" boost
  cmake -S "$WORK/dannan-src" -B "$WORK/dannan-build" -G Ninja -DCMAKE_BUILD_TYPE="$type" \
    -DDANNAN_BUILD_TESTING=OFF -DDANNAN_BUILD_TOOLS=OFF -DCMAKE_INSTALL_PREFIX="$WORK/dannan" "$@"
  cmake --build "$WORK/dannan-build" -j "$JOBS"
  cmake --install "$WORK/dannan-build"
}

dagda() { # build type, then extra cmake arguments; warnings are errors unless an argument says otherwise
  type=$1
  shift
  cmake -S "$ROOT" -B "$WORK/dagda" -G Ninja -DCMAKE_BUILD_TYPE="$type" -DDAGDA_BUILD_TESTING=ON \
    -DDAGDA_WARNINGS_AS_ERRORS=ON -DCMAKE_PREFIX_PATH="$WORK/dannan" "$@"
  cmake --build "$WORK/dagda" -j "$JOBS"
}

instrumented() { # a sanitizer's symbol prefix: both libraries the suite loads must carry it
  for name in dannan dagda; do
    lib=$(find "$WORK/$name" -name "lib$name.so.*" -type f | sort | sed -n 1p)
    [ -n "$lib" ] || { echo "no lib$name.so under $WORK/$name" >&2; exit 1; }
    count=$(nm -D "$lib" | grep -c "$1" || true)
    echo "$lib: $count $1 symbols"
    [ "$count" -gt 0 ] || { echo "not instrumented: $lib" >&2; exit 1; }
  done
}

# The cases that fault a directory through its permissions, which root ignores, so they skip as
# root: run again as nobody (the coordinator, 2026-12-06), until they fault through the file-system
# port's fake instead (the IoC queue).
permission_cases="NodeSeams.AStopInsideTheClaimsCompactionWaitsForItsEndThenComesThrough:NodeSeams.AStopBetweenBackendsComesThroughAndTheNextRunFinishes:StoreRepair.ARootQuestionWhileHoldingsSeedIsRefused"

# Runs its arguments (an env prefix and the command) in the build tree. With Macha's fixtures
# (DAGDA_MACHA_FIXTURES, the Pi gate of record) a skip is a failure, but for the permission cases
# as root, which unprivileged() runs.
suite() {
  log="$WORK/suite.log"
  { (cd "$WORK/dagda" && "$@"); echo $? >"$WORK/suite.status"; } 2>&1 | tee "$log"
  status=$(cat "$WORK/suite.status")
  [ "$status" = 0 ] || exit "$status"
  [ -n "${DAGDA_MACHA_FIXTURES:-}" ] || return 0
  skipped=$(grep '^\[  SKIPPED \] [A-Za-z]' "$log" | awk '{print $4}' | sort -u | grep -v -x -F "$(echo "$permission_cases" | tr ':' '\n')" || true)
  if [ -n "$skipped" ]; then
    echo "skipped in the gate of record, a failure:" >&2
    echo "$skipped" >&2
    exit 1
  fi
}

# Every case of a filter's list must have passed in the log: a filter passes over a name that no
# case bears any more, so a renamed case would go unrun and unseen.
all_passed() { # the list, colons between; the log
  lost=""
  for name in $(echo "$1" | tr ':' ' '); do
    grep -q -F "[       OK ] $name (" "$2" || lost="$lost $name"
  done
  [ -z "$lost" ] || { echo "named here, and did not run and pass:$lost" >&2; exit 1; }
}

# The permission cases as nobody, when the suite ran as root: an env prefix as suite() takes.
# The scratch root Dannan's fixture compiled in (the build tree's test-tmp) is lent to nobody.
# Where an ancestor of the build tree is closed to nobody (the Pis' /root), a private mount
# namespace opens it: a tmpfs over it, and the one entry on the way bound back from the original.
unprivileged() {
  [ "$(id -u)" = 0 ] || return 0
  as_nobody="setpriv --reuid=nobody --regid=nogroup --clear-groups"
  scratch="$WORK/dagda/test-tmp"
  mkdir -p "$scratch"
  closed=""
  next=""
  dir=""
  for part in $(echo "$scratch" | tr '/' ' '); do
    if [ -n "$closed" ]; then
      next=$part
      break
    fi
    dir="$dir/$part"
    $as_nobody test -x "$dir" || closed=$dir
  done
  run="cd $WORK/dagda && $as_nobody env TMPDIR=$scratch $* ./dagda_tests --gtest_filter=$permission_cases"
  owner=$(stat -c %u:%g "$scratch")
  chown nobody:nogroup "$scratch"
  log="$WORK/unprivileged.log"
  status=0
  if [ -z "$closed" ]; then
    sh -c "$run" >"$log" 2>&1 || status=$?
  else
    hold=$(mktemp -d)
    unshare -m sh -c "mount --bind $closed $hold && mount -t tmpfs -o mode=755 tmpfs $closed && mkdir $closed/$next && mount --bind $hold/$next $closed/$next && $run" >"$log" 2>&1 || status=$?
    rmdir "$hold"
  fi
  chown "$owner" "$scratch"
  cat "$log"
  [ "$status" = 0 ] || exit "$status"
  all_passed "$permission_cases" "$log"
}

mkdir -p "$WORK"
case "$STEP" in
  check)
    status=0
    # Without its .git the tree lists nothing, and nothing checked must not pass.
    sources=$(git ls-files '*.h' '*.cpp')
    [ -n "$sources" ] || { echo "git lists no source file here: nothing to check" >&2; exit 1; }
    for file in $(git ls-files '*.h' '*.cpp' '*.h.in'); do
      if ! head -n 7 "$file" | grep -q 'Dagda - The Distributed Object Store'; then
        echo "no header block: $file"
        status=1
      fi
    done
    echo "$sources" | xargs clang-format --dry-run --Werror || status=1
    echo "checked $(echo "$sources" | wc -l) source files"
    exit $status
    ;;
  release)
    dannan Release
    dagda Release
    suite ./dagda_tests
    unprivileged
    ;;
  asan)
    # Every library a sanitizer build links is built with that sanitizer (the
    # maintainer, 2026-11-20): Dannan too, or only Dagda's own code is checked.
    dannan RelWithDebInfo -DDANNAN_SANITIZE=address
    # GCC 14's std::regex raises -Wmaybe-uninitialized under the sanitizers (the
    # 14 known warnings of every ASan gate), so warnings are not errors here.
    dagda RelWithDebInfo -DDAGDA_WARNINGS_AS_ERRORS=OFF -DDANNAN_SANITIZE=address
    instrumented __asan_
    sanitizers="ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1"
    # shellcheck disable=SC2086
    suite env $sanitizers ./dagda_tests
    unprivileged "$sanitizers"
    ;;
  tsan)
    clang="-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++"
    # shellcheck disable=SC2086
    dannan RelWithDebInfo $clang -DDANNAN_SANITIZE=thread
    # shellcheck disable=SC2086
    dagda RelWithDebInfo $clang -DDANNAN_SANITIZE=thread
    instrumented __tsan_
    # The two cases that hold more locks than the deadlock detector tracks run
    # alone with it off, as the release gates do.
    two="DistributedStore.AControlGraphLargerThanTheConnectionBudgetStillPublishes:StoreDistributedStore.RetainDataBatchesALargePublicationWithinBoundedTime"
    # Dannan's suppressions, the stack's one list (proven false positives, each with its
    # reason): Boost.Asio's executor reference count, whose acquire is a fence TSan cannot see.
    supp="$WORK/dannan-src/dannan/test/tsan-suppressions.txt"
    suite env TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1:suppressions=$supp" ./dagda_tests --gtest_filter=-$two
    suite env TSAN_OPTIONS="halt_on_error=1:detect_deadlocks=0:suppressions=$supp" ./dagda_tests --gtest_filter=$two
    all_passed "$two" "$WORK/suite.log"
    unprivileged "TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1:suppressions=$supp"
    ;;
  tidy)
    # Argument order is unspecified, so a value moved into one argument and read in
    # another breaks on some compilers only (Lugh's find, 2026-11-20).
    dannan Release
    dagda Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
    run-clang-tidy -p "$WORK/dagda" -j "$JOBS" -quiet -checks='-*,bugprone-use-after-move' \
      -warnings-as-errors='bugprone-use-after-move' -extra-arg=-Wno-unknown-warning-option
    ;;
  docs)
    # The documentation gate (the maintainer, 2026-11-23). Configuring finds Dannan, so it is
    # installed first; nothing of Dagda's is compiled.
    dannan Release
    rm -rf "$WORK/docs"
    cmake -S "$ROOT" -B "$WORK/docs" -G Ninja -DDAGDA_BUILD_DOCS=ON -DCMAKE_PREFIX_PATH="$WORK/dannan"
    cmake --build "$WORK/docs" --target docs
    ;;
  coverage)
    # The maintainer, 2026-11-20: about 100% coverage on all code. Measured over the library,
    # not its tests or fixtures.
    dannan Release
    dagda Debug -DDAGDA_WARNINGS_AS_ERRORS=OFF -DCMAKE_CXX_FLAGS=--coverage -DCMAKE_EXE_LINKER_FLAGS=--coverage \
      -DCMAKE_SHARED_LINKER_FLAGS=--coverage
    find "$WORK/dagda" -name '*.gcda' -delete
    suite ./dagda_tests
    ignore=inconsistent,inconsistent,mismatch,negative,unused
    lcov --quiet --capture --directory "$WORK/dagda" --ignore-errors "$ignore" --output-file "$WORK/all.info"
    lcov --quiet --extract "$WORK/all.info" "$ROOT/dagda/*" --ignore-errors "$ignore" --output-file "$WORK/library.info"
    lcov --quiet --remove "$WORK/library.info" "$ROOT/dagda/test/*" --ignore-errors "$ignore" --output-file "$WORK/coverage.info"
    rm "$WORK/all.info" "$WORK/library.info"
    lcov --summary "$WORK/coverage.info" --ignore-errors "$ignore"
    ;;
  *)
    echo "unknown step: $STEP" >&2
    exit 2
    ;;
esac
