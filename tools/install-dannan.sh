#!/bin/sh
#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# Installs libdannan-dev from the stack's apt repository, the newest version that
# debian/control's Build-Depends admits (apt alone would take the newest, past the
# range). Dannan is linked as installed, never built from its sources here (the
# maintainer, 2026-12-07). Debian 13, as root.
#
# With --gated it installs the version in tools/dannan-gated instead, the one the
# gate of record ran on. Every package build uses it, so a release's packages ask for
# the same Dannan on every architecture. Move that file when the gate moves.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
apt-get install -y --no-install-recommends curl ca-certificates
curl -fsSLo /etc/apt/sources.list.d/tomcully.sources https://tomcully.com/apt/tomcully.sources
apt-get update
low=$(sed -nE 's/^ libdannan-dev \(>= ([^)]+)\),?$/\1/p' "$ROOT/debian/control" | head -n 1)
high=$(sed -nE 's/^ libdannan-dev \(<< ([^)]+)\),?$/\1/p' "$ROOT/debian/control" | head -n 1)
dannan=$(apt-cache madison libdannan-dev | awk '{print $3}' | while read -r v; do
  dpkg --compare-versions "$v" ge "$low" && dpkg --compare-versions "$v" lt "$high" && echo "$v"
done | sort -V | tail -n 1)
if [ -z "$dannan" ]; then
  echo "no libdannan-dev in [$low, $high) in the apt repository" >&2
  exit 1
fi
if [ "${1:-}" = --gated ]; then
  dannan=$(cat "$ROOT/tools/dannan-gated")
  if ! dpkg --compare-versions "$dannan" ge "$low" || ! dpkg --compare-versions "$dannan" lt "$high"; then
    echo "tools/dannan-gated names $dannan, outside debian/control's [$low, $high)" >&2
    exit 1
  fi
fi
echo "Dannan $dannan, for >= $low and << $high"
# Both packages are named, or apt takes the newest library.
apt-get install -y --no-install-recommends "libdannan-dev=$dannan" "libdannan${dannan%.*}=$dannan"
