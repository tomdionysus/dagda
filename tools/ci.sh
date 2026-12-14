#!/bin/sh
#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# One step of GitHub CI, on Debian 13 as the nodes have it. Dannan is linked as
# installed: libdannan-dev from the stack's apt repository, or the prefix
# DANNAN_PREFIX names. The sanitizer steps alone build it from the tag Dagda pins
# (DANNAN_TAG) under the step's sanitizer: DANNAN_SANITIZE, Dannan's one switch,
# which Dagda honours by the same name.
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
#   tools/ci.sh exports   libdagda's dynamic symbols against tools/exports.txt: any
#                         symbol no line matches fails it
#   tools/ci.sh abi       libdagda against the last release of its minor, by abidiff:
#                         any change but an addition fails it
#
# The gates of record still run on the Pi cluster (CLAUDE.md, "Tests"); this is
# the public build's check.
set -eu

STEP=${1:?usage: tools/ci.sh check|release|asan|tsan|coverage|tidy|docs|exports|abi}
DANNAN_TAG=${DANNAN_TAG:-0.15.0}
JOBS=${JOBS:-$(nproc)}
ROOT=$(pwd)
WORK=$ROOT/build-ci

dannan() { # build type, then extra cmake arguments
  # A dependency is linked, never built from its sources here (the maintainer, 2026-12-07): DANNAN_PREFIX names a
  # sibling's install prefix (a development build of a Dannan not yet released), else the libdannan-dev installed
  # from the stack's apt repository (tools/install-dannan.sh). Only the sanitizer steps still build Dannan from its
  # tag, since an installed Dannan carries no sanitizer and no sanitized package exists (TODO/ACTIVE.md).
  if [ -n "${DANNAN_PREFIX:-}" ]; then
    DANNAN=$DANNAN_PREFIX
    return
  fi
  case " $* " in
    *DANNAN_SANITIZE=*) ;;
    *)
      DANNAN=/usr
      return
      ;;
  esac
  DANNAN=$WORK/dannan
  type=$1
  shift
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
    -DDAGDA_WARNINGS_AS_ERRORS=ON -DCMAKE_PREFIX_PATH="$DANNAN" "$@"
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
permission_cases="NodeSeams.AStopInsideTheClaimsCompactionWaitsForItsEndThenComesThrough:NodeSeams.AStopBetweenBackendsComesThroughAndTheNextRunFinishes:StoreRepair.ARootQuestionWhileHoldingsSeedIsRefused:StoreLocalStore.OpeningAStoreWhosePacksNeedNoCutOpensThemOnlyForReading"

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
  status=0
  if [ -z "$closed" ]; then
    sh -c "$run" || status=$?
  else
    hold=$(mktemp -d)
    unshare -m sh -c "mount --bind $closed $hold && mount -t tmpfs -o mode=755 tmpfs $closed && mkdir $closed/$next && mount --bind $hold/$next $closed/$next && $run" || status=$?
    rmdir "$hold"
  fi
  chown "$owner" "$scratch"
  [ "$status" = 0 ] || exit "$status"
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
  exports)
    # Only what DAGDA_EXPORT marks leaves the library (dagda/export.h; Dannan's exports step): every
    # dynamic symbol libdagda defines, demangled, must match a line of tools/exports.txt, one anchored
    # extended regex per line, # comments. Any other symbol fails the step and is printed.
    dannan Release
    dagda Release -DDAGDA_BUILD_TESTING=OFF
    lib=$(find "$WORK/dagda" -name 'libdagda.so.*.*.*' -type f | sort | sed -n 1p)
    [ -n "$lib" ] || { echo "no libdagda.so under $WORK/dagda" >&2; exit 1; }
    patterns="$WORK/exports.patterns"
    grep -v -e '^[[:space:]]*#' -e '^[[:space:]]*$' "$ROOT/tools/exports.txt" >"$patterns"
    nm -DC --defined-only "$lib" | cut -d' ' -f3- | sort -u >"$WORK/exports.symbols"
    stray=$(grep -v -E -f "$patterns" "$WORK/exports.symbols" || true)
    echo "exports: $(wc -l <"$WORK/exports.symbols") symbols in $lib"
    if [ -n "$stray" ]; then
      echo "exported outside tools/exports.txt:" >&2
      echo "$stray" >&2
      exit 1
    fi
    ;;
  abi)
    # A patch release keeps the ABI (the maintainer, 2026-12-06; Dannan's abi step, ported): the
    # library is compared with the last release of its minor, both built with debug information
    # against the same Dannan and judged by their installed headers. Any change abidiff reports
    # fails it; added symbols are left out, since an addition is a patch's to make, but a virtual
    # added to an interface changes its vtable and is reported. The template instances in
    # tools/abi-suppressions.ini are left out. The first release of a minor has nothing to keep.
    version=$(sed -n 's/^project(dagda VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")
    minor=${version%.*}
    # Between releases the tree may still say the last one's version, which is then the base; a
    # build of a release tag is compared with the one before. DAGDA_ABI_BASE names another.
    skip=
    if [ "$(git -C "$ROOT" describe --exact-match --tags HEAD 2>/dev/null)" = "$version" ]; then
      skip=$version
    fi
    base=$(git -C "$ROOT" tag --list "$minor.*" --sort=-v:refname | grep -vx "${skip:-none}" | head -n 1)
    base=${DAGDA_ABI_BASE:-$base}
    if [ -z "$base" ]; then
      echo "abi: no earlier $minor release; $version may change the ABI"
      exit 0
    fi
    dannan RelWithDebInfo
    rm -rf "$WORK/abi"
    mkdir -p "$WORK/abi"
    git -C "$ROOT" archive --prefix=base/ "$base" | tar -x -C "$WORK/abi"
    for side in base current; do
      src="$WORK/abi/base"
      [ "$side" = current ] && src="$ROOT"
      cmake -S "$src" -B "$WORK/abi/$side-build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DDAGDA_BUILD_TESTING=OFF \
        -DCMAKE_PREFIX_PATH="$DANNAN" -DCMAKE_INSTALL_PREFIX="$WORK/abi/$side"
      cmake --build "$WORK/abi/$side-build" -j "$JOBS"
      cmake --install "$WORK/abi/$side-build"
    done
    old=$(find "$WORK/abi/base" -name 'libdagda.so.*.*.*' | head -n 1)
    new=$(find "$WORK/abi/current" -name 'libdagda.so.*.*.*' | head -n 1)
    # The releases before the promise named their SONAME for the whole version; the one move
    # from that to major.minor is the promise itself, not a break.
    ignore=
    if objdump -p "$old" | grep -q "SONAME *libdagda.so.$base\$"; then
      ignore=--ignore-soname
    fi
    echo "abi: $version against $base"
    set +e
    abidiff $ignore --no-added-syms --no-show-locs --suppressions "$ROOT/tools/abi-suppressions.ini" \
      --headers-dir1 "$WORK/abi/base/include/dagda" --headers-dir2 "$WORK/abi/current/include/dagda" "$old" "$new"
    rc=$?
    set -e
    if [ "$rc" -ne 0 ]; then
      echo "abi: $version breaks $base's ABI (abidiff $rc): a patch may not; make it a minor release" >&2
      exit 1
    fi
    ;;
  docs)
    # The documentation gate (the maintainer, 2026-11-23). Configuring finds Dannan, so it is
    # installed first; nothing of Dagda's is compiled.
    dannan Release
    rm -rf "$WORK/docs"
    cmake -S "$ROOT" -B "$WORK/docs" -G Ninja -DDAGDA_BUILD_DOCS=ON -DCMAKE_PREFIX_PATH="$DANNAN"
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
