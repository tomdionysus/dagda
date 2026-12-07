#!/bin/sh
#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# Installs a Dannan package from the stack's apt repository, the newest version
# that debian/control's Build-Depends admits for libdannan-dev (apt alone would take
# the newest, past the range): libdannan-dev by default, or the one named, such as
# libdannan-asan-dev or libdannan-tsan-dev for a sanitizer step. Dannan is linked as installed, never built from its sources here (the
# maintainer, 2026-12-07). Debian 13, as root.
set -eu

PACKAGE=${1:-libdannan-dev}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
apt-get install -y --no-install-recommends curl ca-certificates
curl -fsSLo /etc/apt/sources.list.d/tomcully.sources https://tomcully.com/apt/tomcully.sources
apt-get update
low=$(sed -nE 's/^ libdannan-dev \(>= ([^)]+)\),?$/\1/p' "$ROOT/debian/control" | head -n 1)
high=$(sed -nE 's/^ libdannan-dev \(<< ([^)]+)\),?$/\1/p' "$ROOT/debian/control" | head -n 1)
dannan=$(apt-cache madison "$PACKAGE" | awk '{print $3}' | while read -r v; do
  dpkg --compare-versions "$v" ge "$low" && dpkg --compare-versions "$v" lt "$high" && echo "$v"
done | sort -V | tail -n 1)
if [ -z "$dannan" ]; then
  echo "no $PACKAGE in [$low, $high) in the apt repository" >&2
  exit 1
fi
echo "$PACKAGE $dannan, for >= $low and << $high"
apt-get install -y --no-install-recommends "$PACKAGE=$dannan"
