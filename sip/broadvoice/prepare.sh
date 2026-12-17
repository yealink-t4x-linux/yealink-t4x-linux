#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Make the BroadVoice16 and BroadVoice32 source tree the build compiles, from
# Broadcom's two release zips, mirrored at github.com/marrold/BroadVoice:
#
#   sip/broadvoice/prepare.sh DL DEST
#
# DL holds the zips: any not there yet is downloaded into it, then both are
# checked against their sha256. DEST is made afresh: DEST/bv16 and DEST/bv32,
# each with, from its release's FixedPoint/, the codec (bvNN/), the common code
# (bvcommon/) and the test vectors (process/); and DEST/COPYING. Then:
#   - line ends are made LF (Broadcom's are CRLF)
#   - bvcommon/basop32.c is left out: it is only an #include of ITU-T's
#     code, which the release does not have; basop/ is ours in its place,
#     and the ITU-T folders get headers that point to it
#   - patches/bvNN-*.patch are applied
# sip/build.sh, test.sh and Buildroot's broadvoice package run it; names.sh
# reads the result. Needs curl (only to download), unzip or cmake, perl, patch.
# See README.md.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
DL=${1:?usage: prepare.sh DL DEST}
DEST=${2:?usage: prepare.sh DL DEST}

URL=https://github.com/marrold/BroadVoice/releases/download/v1.2-stock
SUM16=56bb104ff730d3d19ff179e501b0b775213975ecbd6d94eb9727980504419860
SUM32=6923c6aa21e445a9a3a7faec794333862b3a271ba26650f91dea161ce76d24c2

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }
unpack() { # zip dir
    if command -v unzip >/dev/null; then unzip -q "$1" -d "$2"
    else (cd "$2" && cmake -E tar xf "$1"); fi
}

mkdir -p "$DL"
DL=$(cd "$DL" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
rm -rf "$DEST"
mkdir -p "$DEST"

for c in 16 32; do
    zip=$DL/BroadVoice${c}OpenSource.v1.2.zip
    eval want=\$SUM$c
    [ -f "$zip" ] || curl -fsSL -o "$zip" "$URL/BroadVoice${c}OpenSource.v1.2.zip"
    got=$(sha256 "$zip")
    [ "$got" = "$want" ] || { echo "$zip: sha256 $got, not BroadVoice$c v1.2 ($want)" >&2; exit 1; }
    mkdir -p "$TMP/$c"
    unpack "$zip" "$TMP/$c"
    src=$TMP/$c/BroadVoice$c/FixedPoint
    dst=$DEST/bv$c
    mkdir -p "$dst/itug191lib" "$dst/itug729ilib"

    cp -R "$src/bv$c" "$src/bvcommon" "$src/process" "$dst/"
    rm "$dst/bvcommon/basop32.c"
    for f in "$dst"/bv$c/* "$dst"/bvcommon/*; do
        perl -pi -e 's/\r\n?/\n/g' "$f"
    done

    # where ITU-T's files would go (see the release's readme.txt there), ours
    for h in itug191lib/basop32.h itug729ilib/oper_32b.h; do
        printf '/* Not ITU-T'"'"'s file: ours (sip/broadvoice/README.md) */\n#include "%s"\n' \
            "$HERE/basop/$(basename $h)" > "$dst/$h"
    done

    for p in "$HERE"/patches/bv$c-*.patch; do
        [ -f "$p" ] && patch -s -p1 -d "$dst" < "$p"
    done
done
cp "$HERE/COPYING" "$DEST/COPYING"
