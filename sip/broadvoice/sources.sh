#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The C files of a codec's library, in a tree prepare.sh made: its own and
# the common code, without the test program (bv.c) and its G.192 file
# format (g192.c). broadvoice.cmake lists the same.
#
#   sip/broadvoice/sources.sh SRC 16|32
set -e
SRC=${1:?usage: sources.sh SRC 16|32}
c=${2:?usage: sources.sh SRC 16|32}
SRC=$(cd "$SRC" && pwd)
for f in "$SRC"/bv$c/bv$c/*.c "$SRC"/bv$c/bvcommon/*.c; do
    case "$f" in */bv.c|*/g192.c) ;; *) echo "$f" ;; esac
done
