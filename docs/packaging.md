# Packaging

Dagda is packaged for Debian trixie, on x86-64 and arm64, as Dannan is:

- `libdagda<major.minor>` (for example `libdagda0.9`): the shared library. Its
  SONAME is major.minor, `libdagda.so.0.9`: a minor's patch releases keep its
  ABI (`tools/ci.sh abi` checks each against the minor's last tag) and only a
  new minor changes it, so two minors install side by side and a host built
  against one refuses to load another. A host depends on at least the patch it
  was built with. Only symbols marked `DAGDA_EXPORT` (`dagda/export.h`) leave
  the library, and `tools/ci.sh exports` fails on any other (`tools/exports.txt`).
- `libdagda-dev`: the headers, the `libdagda.so` link and the CMake package
  configuration. It depends on exactly its own build's library and on
  `libdannan-dev`; `find_package(dagda <version> CONFIG)` accepts any patch of
  that minor at or above the one asked for, and finds Dannan through it.
- `dagda-tools`: `dagda-migrate`, which moves a Macha node's layout v18 store
  to v19 in place and proves the data survived (`docs/migration.md`).
- Debug symbols for each, as `-dbgsym` packages.

The packages are built with debhelper from `debian/`, driving the CMake build;
the CMake install rules decide where every file goes, and `debian/rules` splits
them between the packages.

## Without packages

The same install rules serve a prefix, which is how the Macha port consumes
Dagda beside Dannan:

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=<dannan prefix> -DCMAKE_INSTALL_PREFIX=<prefix>
cmake --build build/release -j8 && cmake --install build/release
```

An installed file keeps its source file's modification time: CMake's install copies it
across, and Dagda sets none of its own. A tree unpacked from `git archive` carries the
commit's time, so a newer Dagda installed over an older one in the same prefix can leave
headers older than a consumer's objects, and an incremental build then skips what it must
rebuild. After moving to a new Dagda in a prefix, build the consumer clean, or touch the
installed headers (`find <prefix>/include/dagda -exec touch {} +`). Packages carry
their files' times too, so the same holds after a package upgrade within one minor.

`test/package` is a consumer of that install: configure it with
`-DDAGDA_EXPECTED_VERSION=<version>` and both prefixes on `CMAKE_PREFIX_PATH`,
build it and run `consumer <version>`; it exits 0 when it linked that version.
It also builds `fixture_consumer`, which needs GoogleTest: one case on the
installed in-process cluster fixture (`dagda::test_fixtures`, the headers under
`dagda/test/fixtures/`), as Lugh's and Lir's multi-node tests use it. Run it; it
exits 0 when the case passes.

It compiles every installed fixture header alone as well, so one that includes a
header the install lacks fails the build.

## Building

On Debian trixie, natively for the machine's architecture, from a git
checkout, with Dannan's `libdannan-dev` installed:

```sh
sudo apt install dpkg-dev
sudo apt build-dep ./
tools/build-deb.sh
```

The packages are written to `build-deb/`. The tests run inside the build;
`DEB_BUILD_OPTIONS=nocheck` skips them.

The packages depend on the Dannan they were built against or newer, so a
release's packages are built against the same Dannan on every architecture:
the one its gate ran on, named in `tools/dannan-gated`. As root,
`tools/install-dannan.sh --gated` installs it.

`tools/build-deb.sh` checks this on each machine that builds a release's
packages: it reads the library's Dannan floor and the development package's
from the packages it has just built, and refuses the build when either is not
the version in `tools/dannan-gated`. A build between tags only warns, since it
may be against another Dannan.

## Versions

The version comes from `git describe`. The tag `0.4.0` gives `0.4.0`; a build
three commits later gives `0.4.0+git3.gabc1234`, which sorts after `0.4.0` and
before `0.4.1`. Release tags sit on `main`, so a build on `develop`, where
none is reachable, gives the tree's version and the commit,
`0.4.0+git.gabc1234`. Uncommitted changes add `.dirty`. A build of a tag must
match `project(dagda VERSION ...)` in `CMakeLists.txt`, and the library's
package named in `debian/control` must be `libdagda` and that version's major.minor, or the
script refuses it. A release's version commit changes all three. Only builds of
a tag are released.
