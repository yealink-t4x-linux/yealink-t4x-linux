#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Boot an emulator image as an emulator does (docs/emu-protocol.md, Starting it) and check it:
#   emu/test.sh IMAGE      IMAGE: an unpacked t48s-emu/ folder
# On Linux, on the machine the image is for, with python3. info.json; the programs for this
# machine; the simulator's own script mode; then the audio service, t48-sip with baresip and
# the shell on its screen socket: the hello at the image's level, the screen, the state, off
# hook, and sound from the audio service. CI runs it on each image it publishes.
set -eu
[ $# -eq 1 ] || { echo "usage: $0 IMAGE" >&2; exit 2; }
I=$(cd "$1" && pwd)
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d)
pids=
trap 'for p in $pids; do kill $p 2>/dev/null || true; done; rm -rf "$T"' EXIT
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; for f in "$T"/*.log; do [ -f "$f" ] && { echo "-- $f"; tail -n 20 "$f"; }; done; exit 1; }

python3 - "$I/info.json" "$(sed -n 's/^#define T48_EMU_LEVEL \([0-9]*\).*/\1/p' "$HERE/../shell/emu_proto.h")" <<'END' || fail "info.json"
import json, sys
i = json.load(open(sys.argv[1]))
for k in ('name', 'version', 'commit', 'built', 'arch', 'base', 'emu', 'api'):
    assert k in i, k
assert i['emu'] == int(sys.argv[2]), i['emu']
END
pass "info.json has every field, at this source's emulator level"
case "$(uname -m)" in x86_64) want=x86-64;; aarch64) want=aarch64;; *) want=;; esac
for f in t48-shell t48-audiod t48-audioctl t48-web t48-tls sip/baresip; do
    file -L "$I/bin/$f" | grep -q "ELF.*$want" || fail "bin/$f is not for this machine: $(file -L "$I/bin/$f")"
done
pass "the programs are for this machine ($want)"

P=$T/profile
R=$T/run
mkdir -p "$P/apps" "$P/appdata" "$P/config" "$P/state" "$P/access/keep" "$P/https" "$R/audiod" "$R/web"
mkdir -m 700 "$R/sip"
(cd "$T" && mkdir -p shots && "$I/bin/t48-sim" --apps "$P/apps:$I/apps" --data "$P/appdata" --config "$P/config" \
    --state "$P/state" --script "$HERE/../shell/tests/01-tour.script" > "$T/script.log" 2>&1) || fail "the simulator's script mode"
pass "t48-sim --script: the shell's own tour"

"$I/bin/t48-config" --config "$P/config" set sip user 1001 && "$I/bin/t48-config" --config "$P/config" set sip domain 127.0.0.1
"$I/bin/t48-audiod" --backend "web:$T/sound.sock" --run-dir "$R/audiod" > "$T/audiod.log" 2>&1 &
pids="$pids $!"
{ cat "$I/bin/sip/config"; printf '\nt48audio_socket\t\t%s\n' "$R/audiod/call.sock"; } > "$R/sip.config"
T48_SIP_SETTINGS="$P/config/sip" T48_SIP_CONFIG="$R/sip.config" T48_SIP_RUN="$R/sip" T48_SIP_CERTS="$P/config/certs" \
    T48_SIP_E2E="$P/config/e2e" BARESIP="$I/bin/sip/baresip" "$I/bin/sip/t48-sip" > "$T/sip.log" 2>&1 &
pids="$pids $!"
for i in $(seq 50); do [ -S "$R/sip/ctrl.sock" ] && [ -S "$R/audiod/ctl.sock" ] && break; sleep 0.2; done
[ -S "$R/sip/ctrl.sock" ] || fail "baresip did not start"
pass "the audio service and baresip are up"
"$I/bin/t48-sim" --emu "$T/screen.sock" --model t48s --apps "$P/apps:$I/apps" --data "$P/appdata" --config "$P/config" \
    --state "$P/state" --access "$P/access" --https "$P/https" --audio "$R/audiod/ctl.sock" --sip "$R/sip/ctrl.sock" \
    --web "$R/web" > "$T/shell.log" 2>&1 &
pids="$pids $!"
for i in $(seq 50); do [ -S "$T/screen.sock" ] && break; sleep 0.2; done
python3 "$HERE/../shell/tests/emu/screen.py" "$T/screen.sock" || fail "the screen socket"
grep -q "connected to baresip" "$T/shell.log" || fail "the shell did not reach baresip"
pass "the screen socket, and the shell with baresip"
grep -q "apps' TLS helper: .*/bin/t48-tls\$" "$T/shell.log" || fail "the shell did not find the image's TLS helper"
"$I/bin/t48-tls" --status 1 127.0.0.1 9 2>/dev/null | grep -q "^error connect " || fail "the TLS helper"
pass "the TLS helper, and the shell tells apps of it"
python3 - "$T/sound.sock" <<'END' || fail "the sound socket"
import socket, sys, time
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(b'\0\0' * 1600)
s.settimeout(3)
got, t0 = 0, time.time()
while got < 6400 and time.time() - t0 < 5:
    got += len(s.recv(65536))
assert got >= 6400, got
END
pass "the sound socket: the audio service plays to it"
echo "image passed"
