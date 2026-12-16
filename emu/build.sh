#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Build an emulator image of this checkout (docs/emu-protocol.md), in emu/Dockerfile's container:
#   emu/build.sh OUT    OUT/t48s-emu/ and OUT/t48s-emu-linux-ARCH.tar.gz, ARCH this machine's
# Uncommitted changes are included. Needs Docker (on macOS, Docker Desktop or similar: the image
# is for Linux on this machine's processor). baresip is built once and kept in OUT/cache.
# EMU_EXAMPLES=1 adds libt48's test examples (tones, lamps, mic, fliptest) to the image's apps.
set -e
[ $# -eq 1 ] || { echo "usage: $0 OUT" >&2; exit 2; }
REPO=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd)
docker build -q -t t48s-emu-build "$REPO/emu" >/dev/null
# the checkout read-only; T48_VERSION (unless set, as CI does) and T48_COMMIT from git here
exec docker run --rm -v "$REPO":/src:ro -v "$OUT":/out -e EMU_EXAMPLES="${EMU_EXAMPLES:-}" \
    -e T48_VERSION="${T48_VERSION:-$(git -C "$REPO" describe --tags --always --dirty 2>/dev/null || echo unknown)}" \
    -e T48_COMMIT="${T48_COMMIT:-$(git -C "$REPO" rev-parse HEAD 2>/dev/null || echo unknown)}" \
    -u "$(id -u):$(id -g)" -e HOME=/tmp t48s-emu-build sh /src/emu/mkimage.sh /src /out
