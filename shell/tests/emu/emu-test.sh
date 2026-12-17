#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# emu-test.sh BUILD_DIR: the emulator's side of the shell (docs/emu-protocol.md), for a
# build with EMU=1: t48-app's T48_HOST_BUILD hook, and t48-sim --emu's screen socket.
# Run by make check.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
cd "$1"
B=$PWD
T=$(mktemp -d)
sim=
trap '[ -n "$sim" ] && kill $sim 2>/dev/null; rm -rf "$T"' EXIT
export ARGS="$T/args"
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; exit 1; }
app() { T48_OFFICIAL_FEED="file://$B/feeds/official/index.json" T48_FEED_TIMEOUT=2 ./t48-app --apps "$T/inst:apps" \
    --config "$T/config" --data "$T/data" --state "$T/state" "$@"; }
mkdir -p "$T/inst" "$T/config"
./t48-config --config "$T/config" set feed url1 "file://$B/feeds/1/index.json"

# a build that works: the program is replaced before the app goes in
cat > "$T/build-ok" <<'END'
#!/bin/sh
echo "$@" > "$ARGS"
printf '#!/bin/sh\necho built for this PC\n' > "$1/$3"
chmod 755 "$1/$3"
echo "built $2"
END
chmod 755 "$T/build-ok"
T48_HOST_BUILD="$T/build-ok" app install demo > "$T/out" 2> "$T/err" || fail "install with a build: $(cat "$T/out" "$T/err")"
exe=$(sed -n 's/.*"exec": *"\([^"]*\)".*/\1/p' "$T/inst/demo/manifest.json")
[ "$("$T/inst/demo/$exe")" = "built for this PC" ] && pass "the build's program is the one installed" || fail "program not replaced"
grep -q "built demo" "$T/err" && pass "what the build prints goes to standard error" || fail "build output: $(cat "$T/err")"
set -- $(cat "$T/args")
[ "$2 $3 $4" = "demo $exe file://$B/feeds/1/index.json" ] && [ "${5#file://}" != "$5" ] && pass "it is given the id, the program, the feed and the package's address" || fail "args: $*"

# a build that fails: nothing is installed, and its last line is the error
printf '#!/bin/sh\necho compiling\necho "no compiler"\nexit 1\n' > "$T/build-bad"
chmod 755 "$T/build-bad"
app remove demo > /dev/null
if T48_HOST_BUILD="$T/build-bad" app install demo > "$T/out" 2>&1; then fail "a failed build installed"; fi
[ ! -e "$T/inst/demo" ] && pass "a failed build: nothing installed" || fail "installed after a failed build"
grep -q "no compiler" "$T/out" && pass "and its last line is the error" || fail "error: $(cat "$T/out")"
T48_HOST_BUILD="$T/build-bad" app --machine install demo > "$T/out" 2>/dev/null || true
grep -q "^progress build" "$T/out" && pass "--machine: a build step the Apps screen can show" || fail "progress: $(cat "$T/out")"

# from a file: no addresses
rm -f "$T/args"
T48_HOST_BUILD="$T/build-ok" app install "$B/feeds/2/demo-1.1.0.t48app" > /dev/null 2>&1 || fail "file install"
set -- $(cat "$T/args")
[ $# = 3 ] && pass "from a file: no feed or package address" || fail "file args: $*"

# the screen socket: the hello with the level, the whole screen, the state, the hook
./t48-sim --emu "$T/screen.sock" --apps "$T/inst:apps" --data "$T/data" --config "$T/config" --state "$T/state" 2> "$T/sim.log" &
sim=$!
for i in 1 2 3 4 5 6 7 8 9 10; do [ -S "$T/screen.sock" ] && break; sleep 0.2; done
python3 "$HERE/screen.py" "$T/screen.sock" && pass "the screen socket: hello at level 1, the screen, the state and the hook" || { cat "$T/sim.log"; fail "screen socket"; }
echo "emulator tests passed"
