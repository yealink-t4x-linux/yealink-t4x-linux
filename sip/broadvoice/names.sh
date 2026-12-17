#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Make bvNN/names.h: a #define for every global the codec's library code
# defines, to the same name with bvNN_ in front. Each of the codec's files
# (and our module's file for it) is compiled with -include names.h, so
# BroadVoice16 and BroadVoice32, whose common code shares its names but not
# always its contents, both fit in one program, and nothing of theirs meets
# another library's (they have globals called x2, grid and Levinson).
#
#   sip/broadvoice/names.sh SRC 16|32      SRC: a tree prepare.sh made
#
# Run it again only for a new release of the codecs; the result is in git.
# Needs a C compiler and nm. test.sh checks that the result leaves no global
# without a prefix.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=${1:?usage: names.sh SRC 16|32}
c=${2:?usage: names.sh SRC 16|32}
SRC=$(cd "$SRC" && pwd)
D=$HERE/bv$c
CC=${CC:-cc}

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
: > "$D/names.h"
for f in $(sh "$HERE/sources.sh" "$SRC" $c); do
    $CC -c -O1 -fno-common -w -DWMOPS=0 -I"$D" -I"$SRC/bv$c/bv$c" -I"$SRC/bv$c/bvcommon" \
        -o "$TMP/$(basename "$f" .c).o" "$f"
done

{
    echo "/* Made by names.sh from the BroadVoice$c code: do not edit."
    echo " * Every global of the codec, renamed bv${c}_ (see names.sh). */"
    echo "#ifndef BV${c}_NAMES_H"
    echo "#define BV${c}_NAMES_H"
    # Mach-O puts _ before C names; ELF does not
    nm -g "$TMP"/*.o | awk 'NF == 3 && $2 != "U" { print $3 }' | sed 's/^_//' |
        grep -v '^bv_' | sort -u | awk -v p="bv${c}_" '{ printf "#define %s %s%s\n", $1, p, $1 }'
    echo "#endif"
} > "$TMP/names.h"
mv "$TMP/names.h" "$D/names.h"
echo "bv$c/names.h: $(grep -c "^#define .* bv${c}_" "$D/names.h") names"
