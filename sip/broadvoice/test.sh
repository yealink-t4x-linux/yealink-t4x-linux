#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# BroadVoice16 and BroadVoice32 as built here, against Broadcom's test
# vectors: the encoder's bits and the decoder's samples, with no frames lost
# and with 10% lost (concealed), must be the same to the bit. Then that
# every global the codecs define has its prefix (names.sh), as the two
# share one program with baresip.
#
#   sip/broadvoice/test.sh            any machine with a C compiler and nm
#   CC="clang -fsanitize=undefined" sip/broadvoice/test.sh
#   RUN=qemu-arm CC=... sip/broadvoice/test.sh     another architecture's build
#
# The source is prepared (prepare.sh) from the zips in $DL, the same folder
# as sip/build.sh's, downloading them if they are not there.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
CC=${CC:-cc}
RUN=${RUN:-}
DL=${DL:-${T:-$HOME/src-build/t48s}/dl}
W=${TMPDIR:-/tmp}/t48-broadvoice-test
rm -rf "$W" && mkdir -p "$W"
FAILS=0

sh "$HERE/prepare.sh" "$DL" "$W/src"

check() {   # codec ours Broadcom's what
    if cmp -s "$W/$1/$2" "$W/src/bv$1/process/$3"; then echo "PASS BV$1 $4"
    else echo "FAIL BV$1 $4"; FAILS=$((FAILS + 1)); fi
}

for c in 16 32; do
    S=$W/src/bv$c
    mkdir -p "$W/$c"
    flags="-std=gnu99 -O2 -Wall -Wno-unused-but-set-variable -DWMOPS=0 -DG192BITSTREAM=1 -include $HERE/bv$c/names.h -I$S/bv$c -I$S/bvcommon"
    objs=
    for f in $(sh "$HERE/sources.sh" "$W/src" $c) "$S/bv$c/bv.c" "$S/bv$c/g192.c" "$HERE/basop/basop.c"; do
        o=$W/$c/$(basename "$f" .c).o
        $CC $flags -c -o "$o" "$f"
        objs="$objs $o"
    done
    $CC -o "$W/$c/bv$c" $objs

    P=$S/process
    (cd "$W/$c" &&
        $RUN ./bv$c enc "$P/tv.raw" out.bv$c >/dev/null 2>&1 &&
        $RUN ./bv$c dec "$P/tv.bv$c.ref" out.raw >/dev/null 2>&1 &&
        $RUN ./bv$c dec "$P/tv.bfe10.bv$c" out.bfe10.raw >/dev/null 2>&1) || { echo "FAIL BV$c: the test program stopped"; FAILS=$((FAILS + 1)); }
    check $c out.bv$c tv.bv$c.ref "encoder, bit-exact"
    check $c out.raw tv.bv$c.ref.raw "decoder, bit-exact"
    check $c out.bfe10.raw tv.bv$c.bfe10.ref.raw "decoder with 10% of frames lost, bit-exact"

    # every global of the library has the codec's prefix, or basop's
    # (AddressSanitizer adds a __odr_asan. marker for each)
    bad=$(cd "$W/$c" && rm -f bv.o g192.o && nm -g *.o | awk 'NF == 3 && $2 != "U" { print $3 }' |
          sed 's/^_//; s/^_*odr_asan\.//' | grep -v "^bv${c}_\|^bv_" || true)
    if [ -z "$bad" ]; then echo "PASS BV$c every global prefixed"
    else echo "FAIL BV$c globals without a prefix:" $bad; FAILS=$((FAILS + 1)); fi
done

[ $FAILS = 0 ] && echo "all passed" || { echo "$FAILS failed"; exit 1; }
