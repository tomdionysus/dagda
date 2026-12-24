#!/bin/sh
#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# Builds the Debian packages (libdagda<major.minor>, libdagda-dev, dagda-tools and
# debug symbols) on Debian trixie from a git checkout, natively for the
# machine's architecture, with Dannan's packages installed. The packages are
# written to build-deb/.
#
#   sudo apt install dpkg-dev && sudo apt build-dep ./
#   tools/build-deb.sh [dpkg-buildpackage options]
#
# The version comes from `git describe`: the tag 0.4.0 gives 0.4.0, and a build
# three commits later 0.4.0+git3.gabc1234, which sorts after 0.4.0 and before
# 0.4.1; where no tag is reachable (develop), the tree's version and the commit,
# 0.4.0+git.gabc1234. Uncommitted changes add .dirty. DEB_BUILD_OPTIONS=nocheck skips the
# tests. debian/control names the library's package for the CMake version's major.minor.
#
# DAGDA_RELEASE=0.5.0 builds a release's packages from its deb/0.5.0 branch,
# where a packaging fix lands after the tag: the version is the release's, and
# the build is refused unless the tree differs from the tag only in packaging
# (debian/, this script, .github/), so the code is exactly the tag's.

set -eu

top=$(git rev-parse --show-toplevel)
cd "$top"

project=$(sed -nE 's/^project\(dagda VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' CMakeLists.txt)

# Release tags sit on main, which develop does not reach: a build where none is
# reachable is the tree's version and the commit.
if [ -n "${DAGDA_RELEASE:-}" ]; then
    if ! git rev-parse -q --verify "refs/tags/$DAGDA_RELEASE" >/dev/null; then
        echo "build-deb.sh: there is no tag $DAGDA_RELEASE" >&2
        exit 1
    fi
    if ! git diff --quiet "refs/tags/$DAGDA_RELEASE" -- . ':!debian' ':!tools/build-deb.sh' ':!.github'; then
        echo "build-deb.sh: the tree differs from $DAGDA_RELEASE outside its packaging" >&2
        exit 1
    fi
    describe="$DAGDA_RELEASE, packaged at $(git describe --tags --always)"
    version=$DAGDA_RELEASE
elif describe=$(git describe --tags --match '[0-9]*.[0-9]*.[0-9]*' --dirty 2>/dev/null); then
    version=$(echo "$describe" | sed -E 's/-([0-9]+)-g([0-9a-f]+)/+git\1.g\2/; s/-dirty$/.dirty/')
else
    describe=$(git describe --always --dirty)
    version="$project+git.g$(echo "$describe" | sed -E 's/-dirty$/.dirty/')"
fi
library=$(sed -n 's/^Package: \(libdagda[0-9].*\)/\1/p' debian/control)
if [ "$library" != "libdagda${project%.*}" ]; then
    echo "build-deb.sh: debian/control names $library and CMakeLists.txt says $project (libdagda${project%.*})" >&2
    exit 1
fi
# A build of a tag is a release, and has to be the version the tree says.
# Between tags the tree may already carry the next one.
case "$version" in
    *+git*) ;;
    "$project" | "$project".dirty) ;;
    *)
        echo "build-deb.sh: the tag says $describe and CMakeLists.txt says $project" >&2
        exit 1
        ;;
esac

# One job per CPU unless the caller says otherwise.
case " ${DEB_BUILD_OPTIONS:-} " in
    *" parallel="*) ;;
    *) export DEB_BUILD_OPTIONS="${DEB_BUILD_OPTIONS:+$DEB_BUILD_OPTIONS }parallel=$(nproc)" ;;
esac

cat >debian/changelog <<END
dagda ($version) trixie; urgency=medium

  * Built from $describe.

 -- tomdionysus <tomdionysus@users.noreply.github.com>  $(date -R)
END

dpkg-buildpackage -us -uc -b "$@"

# The library takes its Dannan floor from the Dannan installed here (shlibs), and the
# development package's is written in debian/control. A release's packages ask for the
# same Dannan on every architecture, the one in tools/dannan-gated: each machine that
# builds them refuses anything else, so two architectures cannot differ. A build between
# tags may be against another Dannan, and only says so.
gated=$(cat tools/dannan-gated)
floor() {
    dpkg-deb -f "$1" Depends | tr ',' '\n' | sed -nE "s/^ *$2 \(>= ([^)]+)\).*/\1/p" | head -n 1
}
library_floor=$(floor ../"$library"_"$version"_*.deb 'libdannan[0-9.]+')
dev_floor=$(floor ../libdagda-dev_"$version"_*.deb 'libdannan-dev')
differs=
if [ "$library_floor" != "$gated" ]; then
    differs="$library asks for Dannan >= ${library_floor:-nothing}"
fi
if [ "$dev_floor" != "$gated" ]; then
    differs="${differs:+$differs; }libdagda-dev asks for libdannan-dev >= ${dev_floor:-nothing}"
fi
if [ -n "$differs" ]; then
    case "$version" in
        *+git* | *.dirty)
            echo "build-deb.sh: warning: $differs; tools/dannan-gated says $gated" >&2
            ;;
        *)
            echo "build-deb.sh: $differs; tools/dannan-gated says $gated (tools/install-dannan.sh --gated installs it)" >&2
            exit 1
            ;;
    esac
fi

mkdir -p build-deb
for f in ../libdagda*_"$version"_*.deb ../dagda*_"$version"_*.deb ../dagda_"$version"_*.buildinfo ../dagda_"$version"_*.changes; do
    if [ -e "$f" ]; then mv "$f" build-deb/; fi
done
ls -l build-deb/*"$version"*
