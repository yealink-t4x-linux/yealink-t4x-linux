#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The G.726-32 coder on its own (g726-unit.c). A call that uses it is in
# call-test.sh ("g726").
#   sip/test/g726-test.sh        any machine with a C compiler
set -e
SIP=$(cd "$(dirname "$0")/.." && pwd)
W=${TMPDIR:-/tmp}/t48-g726-test
mkdir -p "$W"
cc -std=gnu99 -Wall -Wextra -O1 -I"$SIP/modules/t48g726" -o "$W/g726-unit" \
    "$SIP/test/g726-unit.c" "$SIP/modules/t48g726/g726.c" -lm
"$W/g726-unit"
