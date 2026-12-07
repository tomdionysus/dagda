# Contributing to Dagda

Everyone taking part follows the [Code of Conduct](CODE_OF_CONDUCT.md).

## Read first

`TODO/ACTIVE.md` is the plan and `TODO/COMPLETED.md` is the record. Dagda is
the store of a stack of projects with one set of conventions:
[Dannan](https://github.com/tomdionysus/dannan) the network layer, Dagda, and
[Lugh](https://github.com/tomdionysus/lugh) the directory.
`TODO/2026-11-03-stack.md` says what each owns. Dagda and Lugh use Dannan as
their network layer, Lugh uses Dagda as its datastore, and no code is
duplicated between them (the maintainer, 2026-11-03).
[Macha](https://github.com/tomdionysus/macha) is the first customer: Macha is
ported onto Dannan and Dagda with no loss of function. Dagda is written from
the design, never transcribed from Macha.

[Dannan's CONTRIBUTING.md](https://github.com/tomdionysus/dannan/blob/main/CONTRIBUTING.md)
is the reference text for the conventions the stack shares; this file is kept
identical to it in everything but the project's name, its build line and its
"Read first".

The four laws and five disciplines (`docs/principles-and-laws.md`, a verbatim copy
of Macha's) govern every change here, cited by number. A change that touches
scheduling, admission, priority, retry or recovery says which law it serves and
which discipline it follows.

## Branches

- `main` is the last stable state. Nothing is committed to it directly; stable
  states reach it by merging `develop`.
- `develop` is where work happens.
- Work that needs isolation branches off `develop` as `feature/<short-name>` and
  merges back into `develop`.

## Tags and releases

- Tags are exactly `x.y.z` semver: annotated, no `v` prefix, no suffix, cut from
  `main`.
- The tag, the CMake `project(... VERSION ...)` and `--version` are the same
  number.

## Commits

- Subjects are short imperative prose. No emoji, no ticket prefixes.
- Keep unrelated changes in separate commits: a move, a rename, a fix and a feature
  are four commits. A commit that moves files does not change their content.
- A commit message ends with its last line of prose. No tool attribution trailers.

## Building and testing

Dagda links an installed Dannan of the pinned minor, at least the pinned patch
(`find_package(dannan 0.15.0 CONFIG)`; Dannan keeps its ABI across a minor's
patches, and only within a minor). A dependency is linked, never copied or
built from its sources inside Dagda's tree (the maintainer, 2026-12-07). On
Debian 13, install `libdannan-dev` from the stack's apt repository, the newest
that `debian/control` admits; it brings the stack's Boost:

```
sudo tools/install-dannan.sh
```

Elsewhere, or for a Dannan not yet released, use Dannan's own install prefix
(built in Dannan's checkout by its instructions) and name it in
`CMAKE_PREFIX_PATH`, or in `DANNAN_PREFIX` for `tools/ci.sh`.

A sanitizer build links the Dannan built with the same sanitizer and configures Dagda
with it too: `-DDANNAN_SANITIZE=address` (ASan with UBSan) or `thread` (TSan), with
`libdannan-asan-dev` (`/opt/dannan/asan`) or `libdannan-tsan-dev` (`/opt/dannan/tsan`) in
`CMAKE_PREFIX_PATH`, from Dannan 0.15.0 (`sudo tools/install-dannan.sh libdannan-asan-dev`).
Never link a plain Dannan into a sanitizer build; `tools/ci.sh` checks each library with
`nm -D` for `__asan_` or `__tsan_` symbols.

Then:

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDAGDA_BUILD_TESTING=ON -DDAGDA_WARNINGS_AS_ERRORS=ON \
  -DCMAKE_PREFIX_PATH=<Dannan's prefix, where it is not /usr>
cmake --build build -j8
./build/dagda_tests
```

Add your OpenSSL prefix to `CMAKE_PREFIX_PATH` where it is not on the default
path; Dannan's package configuration finds the stack's Boost. Run the test binary rather than `ctest`. GitHub CI
(`tools/ci.sh`) runs the format check, the Release suite on x86-64 and arm64,
ASan/UBSan, TSan, clang-tidy and coverage on every push and pull request.
Sanitizers also run before a release. Multi-node beds (`test/compose/`) are run
by hand, never in the per-commit gate.

A gate of record skips nothing. The cases that read Macha's real state (`Macha093*`,
`Macha0934*`, `Heads*Fixture`, `HeadsReplicaBytes`, `HeadsTreeState`, `HeadsConformance`,
`MigrateHeadsTool`) skip unless `DAGDA_MACHA_FIXTURES` names Macha's fixture set, which
never goes to GitHub, so they skip there; the maintainer's own gate sets it, and then
`tools/ci.sh` fails on any skip. Three cases fault a directory through its permissions,
which root ignores: as root they skip in the suite, and `tools/ci.sh` runs them again as
`nobody`. A skip count above 0 in a gate of record is a failure, not a note.

Write tests from the design, the laws and the function inventory, not from the
current behaviour.

## Dependencies

Dannan, the stack's Boost 1.92.0 (Asio) and OpenSSL, plus GoogleTest for the test build. Prefer
writing something by hand over adding a library, and say so if a dependency
really is the right call.

## Layout

One layout for the stack, as Dannan's CONTRIBUTING.md "Layout" gives it, with `<p>` = `dagda`: the library target `dagda` in `dagda/`,
public headers in `dagda/include/dagda/`, subsystems in
`dagda/<subsystem>/` (`domain`, `store`, `ledger`, `heads`, `lease`),
interfaces in `dagda/contract/`, tests in `dagda/test/` (one binary
`dagda_tests`), fuzz targets in `dagda/fuzz/`, tools in `tools/`, beds in
`test/compose/`. No presets.

## Shared code

What more than one project needs lives once, in the lowest project that
needs it, and the others link it. Dagda links Dannan's crypto primitives,
durable files, byte codec, thread-safety contract, time sources, logging (a
logger from `Context::logger`), Status surface and test fixtures, and writes
none of its own. When Dagda finds itself writing something another project
has, or needs, it asks that project's session instead.

## Errors

An operation that could not happen throws (`std::invalid_argument` for a
caller's mistake, `std::runtime_error` or a named subclass for bytes or a
system that refused). An operation that happened returns its result, and one
that happened on more than one node returns its evidence (who answered, what
failed and why), never a bare boolean. A read that finds nothing succeeds
with an empty value.

## Style

- Formatting is `.clang-format` (Google base, 160 columns): run `clang-format -i`
  on the files you changed. Two-space indent, `#pragma once`, braces on the same
  line, headers `.h`.
- `snake_case` for functions, methods, variables and files; `PascalCase` for
  types; private and protected members prefixed with `_`. Namespaces are
  `<project>::<subsystem>`.
- Every source file starts with the Dagda header block; copy it from any existing source file.
- No emoji anywhere.
- Dependency injection over globals; the only process global is the io context.
- Each component logs through its own scoped logger.
- Thread-safety annotations on every guarded member; contracts declare their waits
  and thread safety beside each operation.
- Comments are sparse and explain intent, not mechanics.

## Plan

`TODO/ACTIVE.md` is the plan and `TODO/COMPLETED.md` is the record. Move items
across as they land.
