#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Build an emulator image (docs/emu-protocol.md) from a firmware source tree:
#   emu/mkimage.sh SRC OUT
# on Debian trixie with emu/Dockerfile's packages (emu/build.sh runs it there; CI too). SRC is only
# read. Writes OUT/t48s-emu/, OUT/t48s-emu-linux-ARCH.tar.gz and its .sha256; keeps baresip in
# OUT/cache by the hash of sip/, and its work in OUT/work. Any failure stops it: an image without
# calls or the web setup page is not an image.
#   T48_VERSION, T48_COMMIT   what it was built from (default: git describe and HEAD of SRC)
#   EMU_EXAMPLES=1            libt48's test examples too: tones, lamps, mic, fliptest
set -eu
[ $# -eq 2 ] || { echo "usage: $0 SRC OUT" >&2; exit 2; }
SRC=$(cd "$1" && pwd)
mkdir -p "$2"
OUT=$(cd "$2" && pwd)
W=$OUT/work
CACHE=$OUT/cache
I=$OUT/t48s-emu
JOBS=$(nproc 2>/dev/null || echo 4)
VERSION=${T48_VERSION:-$(git -C "$SRC" describe --tags --always --dirty 2>/dev/null || echo unknown)}
COMMIT=${T48_COMMIT:-$(git -C "$SRC" rev-parse HEAD 2>/dev/null || echo unknown)}
case "$(uname -m)" in x86_64) ARCH=amd64;; aarch64) ARCH=arm64;; *) echo "no emulator image for $(uname -m)" >&2; exit 2;; esac
BASE=$(. /etc/os-release && echo "$ID-$VERSION_ID")
EMU_LEVEL=$(sed -n 's/^#define T48_EMU_LEVEL \([0-9]*\).*/\1/p' "$SRC/shell/emu_proto.h")
API=$(sed -n 's/^#define T48_API_LEVEL \([0-9]*\).*/\1/p' "$SRC/libt48/include/t48_proto.h")
[ -n "$EMU_LEVEL" ] && [ -n "$API" ] || { echo "no emulator or API level in $SRC" >&2; exit 1; }

rm -rf "$W" "$I"
mkdir -p "$W" "$I/bin" "$I/apps" "$CACHE"
echo "== $VERSION ($ARCH, $BASE, emulator level $EMU_LEVEL, API $API)"

# the firmware's own Makefiles, their output in W; EMU=1 for the emulator's backends
echo "== libt48, shell, audio service, web setup page"
L=$W/libt48
make -s -j"$JOBS" -C "$SRC/libt48" O="$L" "$L/libt48.a" "$L/examples/clock/clock" \
    $([ -n "${EMU_EXAMPLES:-}" ] && echo "$L/examples/tones/tones $L/examples/lamps/lamps $L/examples/mic/mic $L/examples/fliptest/fliptest")
make -s -j"$JOBS" -C "$SRC/shell" O="$W/shell" LIB="$L/libt48.a" EMU=1 T48_VERSION="$VERSION" "$W/shell/t48-shell"
# linked to the system's libraries, as everything else here, not statically as for the phone
make -s -j"$JOBS" -C "$SRC/audiod" O="$W/audiod" EMU=1 LDFLAGS="-Wl,--gc-sections -lm" all
make -s -j"$JOBS" -C "$SRC/webconfig" O="$W/web" LIB="$L/libt48.a" T48_VERSION="$VERSION" "$W/web/t48-web"
install -m 0755 "$W/shell/t48-shell" "$W/audiod/t48-audiod" "$W/audiod/t48-audioctl" "$W/web/t48-web" "$I/bin/"
# the TLS helper apps run (docs/tls.md; emulator level 2), against the phone's mbedTLS version built
# here, linked statically: the system an image runs on has no mbedTLS
echo "== the TLS helper"
M=$(sh "$SRC/tools/host-mbedtls.sh" "$W/mbedtls")
make -s -C "$SRC/tls" O="$W/tls" MBEDTLS="$M" "$W/tls/t48-tls"
install -m 0755 "$W/tls/t48-tls" "$I/bin/"
for n in t48-sim t48-app t48-config; do ln -s t48-shell "$I/bin/$n"; done

# SIP: baresip with the firmware's modules, for this machine (sip/build.sh). It builds OpenSSL,
# libre and opus too, which takes minutes: kept in CACHE by the hash of sip/
echo "== SIP (baresip)"
H=$(cd "$SRC/sip" && find . -type f ! -path './test/*' | LC_ALL=C sort | xargs sha256sum | sha256sum | cut -c1-16)
S=$CACHE/sip-$ARCH-$H
if [ -x "$S/bin/baresip" ]; then
    echo "   from the cache (sip/ $H)"
else
    echo "   building for sip/ $H: some minutes, once"
    rm -rf "$S.tmp" "$W/sip"
    mkdir -p "$CACHE/dl" "$W/sip"
    if ! TARGET=host T="$W/sip" DL="$CACHE/dl" OUT="$S.tmp" sh "$SRC/sip/build.sh" > "$W/sip.log" 2>&1 || [ ! -x "$S.tmp/bin/baresip" ]; then
        tail -n 20 "$W/sip.log" >&2
        echo "baresip failed to build (the whole log: $W/sip.log)" >&2
        exit 1
    fi
    rm -rf "$S"
    mkdir -p "$S/bin"
    cp "$S.tmp/bin/baresip" "$S/bin/"
    [ -d "$S.tmp/share/licences" ] && cp -r "$S.tmp/share/licences" "$S/licences"
    rm -rf "$S.tmp" "$W/sip"
fi
mkdir -p "$I/bin/sip"
cp "$S/bin/baresip" "$SRC/sip/t48-sip" "$SRC/sip/config/config" "$I/bin/sip/"
[ -d "$S/licences" ] && cp -r "$S/licences" "$I/bin/sip/licences"

# the phone's built-in apps (buildroot/package/libt48), and the examples if asked for
echo "== apps"
apps=clock
[ -n "${EMU_EXAMPLES:-}" ] && apps="$apps tones lamps mic fliptest"
for a in $apps; do cp -r "$L/examples/$a" "$I/apps/$a"; rm -f "$I/apps/$a"/*.o; echo "   $a"; done

# what installing an app needs, laid out as the app SDK is (sdk/assemble.sh): app.mk builds an
# app's PC program against this libt48's source
echo "== sdk"
T=$I/sdk/share/t48
mkdir -p "$T/libt48" "$I/sdk/bin"
cp -r "$SRC/libt48/Makefile" "$SRC/libt48/LICENSE" "$SRC/libt48/README.md" "$SRC/libt48/include" "$SRC/libt48/src" "$T/libt48/"
install -m 0644 "$SRC/sdk/app.mk" "$SRC/sdk/README.md" "$T/"
echo "$API" > "$T/api"
echo "$VERSION $(date -u +%Y-%m-%d)" > "$T/VERSION"
install -m 0755 "$SRC/sdk/t48-pack" "$I/sdk/bin/t48-pack"
ln -s ../../bin/t48-shell "$I/sdk/bin/t48-sim"

strip "$I/bin/t48-shell" "$I/bin/t48-audiod" "$I/bin/t48-audioctl" "$I/bin/t48-web" "$I/bin/sip/baresip"
cat > "$I/info.json" <<END
{"name":"$VERSION","version":"$VERSION","commit":"$COMMIT","built":"$(date -u +%Y-%m-%dT%H:%M:%SZ)","arch":"$ARCH","base":"$BASE","emu":$EMU_LEVEL,"api":$API}
END

TGZ=t48s-emu-linux-$ARCH.tar.gz
tar -C "$OUT" -czf "$OUT/$TGZ" t48s-emu
(cd "$OUT" && sha256sum "$TGZ" > "$TGZ.sha256")
rm -rf "$W"
echo "== $TGZ ($(du -h "$OUT/$TGZ" | cut -f1)) and t48s-emu/"
