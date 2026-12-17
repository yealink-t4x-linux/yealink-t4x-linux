#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# sideload.sh BUILD_DIR: apps from a file or an address (issue 134, docs/apps.md#apps-from-a-file-or-an-address).
# t48-app inspect says what is in a package and installs nothing; every check of an install
# still refuses; a package from a file or an address never takes the place of an app a
# feed installed; install https://... downloads it from a local https server, with a
# --sha256 that matches and one that does not, and is recorded as a file; http:// and
# file:// are refused; fetch downloads only. Run by make check (needs openssl).
set -e
cd "$1"
B=$PWD
T=$(mktemp -d)
SRV=
trap 'kill $SRV 2>/dev/null; rm -rf "$T"' EXIT
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; exit 1; }
app() { T48_OFFICIAL_FEED="file://$B/feeds/3/index.json" T48_FEED_TIMEOUT=2 ./t48-app --apps "$T/inst:apps" --config "$T/config" \
    --data "$T/data" --state "$T/state" "$@"; }
mkdir -p "$T/inst" "$T/config"
DEMO=$B/feeds/2/demo-1.1.0.t48app

# inspect: what it is, and nothing installed
app --machine inspect "$DEMO" > "$T/out"
grep -qx "id	demo" "$T/out" && grep -qx "version	1.1.0" "$T/out" && grep -qx "name	Demo" "$T/out" &&
    grep -qx "permissions	network" "$T/out" && grep -qx "installed	no" "$T/out" && grep -qx "refused	-" "$T/out" &&
    pass "inspect: id, name, version, permissions; not installed, not refused" || fail "inspect: $(cat "$T/out")"
sha=$(sha256sum "$DEMO" | cut -d' ' -f1)
grep -qx "sha256	$sha" "$T/out" && grep -qx "size	$(wc -c < "$DEMO" | tr -d ' ')" "$T/out" &&
    pass "inspect: the package's SHA-256 and size" || fail "inspect sha: $(cat "$T/out")"
[ ! -e "$T/inst/demo" ] && [ -z "$(ls -A "$T/inst" | grep -v '^\.lock$' || true)" ] && pass "inspect installs nothing and leaves nothing" || fail "inspect left: $(ls -A "$T/inst")"

# every check of an install refuses in inspect too
for p in evil link; do
    if app inspect "$B/feeds/$p.t48app" >/dev/null 2>"$T/err"; then fail "inspect took $p"; fi
done
pass "inspect: a file that climbs out of its folder, and a link, refused"
if app inspect "$B/feeds/1/future-3.0.0.t48app" >/dev/null 2>"$T/err"; then fail "inspect took future"; fi
grep -q "needs app API 99" "$T/err" && pass "inspect: an API level that is too new" || fail "future: $(cat "$T/err")"
if app inspect "$B/feeds/10/orphan.mod-1.0.0.t48app" >/dev/null 2>"$T/err"; then fail "inspect took orphan.mod"; fi
grep -q "is a module of nothere: install nothere first" "$T/err" && pass "inspect: a module before its app" || fail "orphan: $(cat "$T/err")"

# from a file, then replaced from a file: allowed
app install "$DEMO" >/dev/null && grep -qx "demo file" "$T/state/app-sources" && pass "install from a file: recorded as file" || fail "file install"
app --machine inspect "$DEMO" > "$T/out"
grep -qx "installed	1.1.0" "$T/out" && grep -qx "source	file" "$T/out" && grep -qx "refused	-" "$T/out" &&
    pass "inspect: installed from a file, which a file may replace" || fail "inspect again: $(cat "$T/out")"
app install "$B/feeds/1/demo-1.0.0.t48app" >/dev/null && pass "a file replaces an app from a file" || fail "file over file"

# an app a feed installed: a file may not replace it
app install memo >/dev/null
app --machine inspect "$B/feeds/4/memo-1.1.0.t48app" > "$T/out"
grep -qx "source	official" "$T/out" && grep -qx "refused	memo is installed from Official: remove it first" "$T/out" &&
    pass "inspect: memo from the official feed is refused" || fail "inspect memo: $(cat "$T/out")"
if app install "$B/feeds/4/memo-1.1.0.t48app" >/dev/null 2>"$T/err"; then fail "a file replaced memo"; fi
grep -q "memo is installed from Official: remove it first" "$T/err" && grep -q '"version": "1.0.0"' "$T/inst/memo/manifest.json" &&
    grep -qx "memo official" "$T/state/app-sources" && pass "install from a file over memo: refused, memo as it was" || fail "memo: $(cat "$T/err")"
./t48-config --config "$T/config" set feed url1 "file://$B/feeds/7/index.json"
app --from 7 install kite >/dev/null
if app install "$B/feeds/6/kite-1.0.0.t48app" >/dev/null 2>"$T/err"; then fail "a file replaced kite"; fi
grep -q "kite is installed from 7: remove it first" "$T/err" && pass "and an app from an added feed, named" || fail "kite: $(cat "$T/err")"
app remove memo >/dev/null && app install "$B/feeds/4/memo-1.1.0.t48app" >/dev/null && pass "removed first, it goes in" || fail "memo after remove"

# addresses
for u in "http://127.0.0.1/x.t48app" "file://$DEMO" "ftp://127.0.0.1/x.t48app"; do
    if app install "$u" >/dev/null 2>"$T/err"; then fail "installed from $u"; fi
    grep -q "only https:// addresses" "$T/err" || fail "$u: $(cat "$T/err")"
done
pass "http://, file:// and ftp:// refused"
if command -v openssl >/dev/null; then
    mkdir -p "$T/www"
    cp "$B/feeds/7/lark-1.0.0.t48app" "$T/www/lark.t48app"
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$T/key.pem" -out "$T/cert.pem" -days 1 -subj /CN=127.0.0.1 \
        -addext subjectAltName=IP:127.0.0.1 >/dev/null 2>&1
    python3 - "$T/www" "$T/cert.pem" "$T/key.pem" "$T/port" <<'PY' &
import http.server, functools, ssl, sys
h = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
h.func.log_message = lambda *a: None
s = http.server.HTTPServer(("127.0.0.1", 0), h)
c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
c.load_cert_chain(sys.argv[2], sys.argv[3])
s.socket = c.wrap_socket(s.socket, server_side=True)
open(sys.argv[4], "w").write(str(s.server_address[1]))
s.serve_forever()
PY
    SRV=$!
    for i in 1 2 3 4 5 6 7 8 9 10; do [ -s "$T/port" ] && break; sleep 0.2; done
    U="https://127.0.0.1:$(cat "$T/port")"
    export CURL_CA_BUNDLE="$T/cert.pem"
    lsha=$(sha256sum "$T/www/lark.t48app" | cut -d' ' -f1)
    bad=$(echo "$lsha" | tr '0-9a-f' '1-9a-f0')
    if app install "$U/lark.t48app" --sha256 "$bad" >/dev/null 2>"$T/err"; then fail "installed with the wrong SHA-256"; fi
    grep -q "checksum mismatch" "$T/err" && [ ! -e "$T/inst/lark" ] && pass "an address with a SHA-256 that does not match: refused" || fail "bad sha: $(cat "$T/err")"
    app install "$U/lark.t48app" --sha256 "$lsha" >/dev/null && [ -x "$T/inst/lark/clock" ] && grep -qx "lark file" "$T/state/app-sources" &&
        pass "an address with a SHA-256 that matches: installed, recorded as file" || fail "good sha"
    app remove lark >/dev/null
    app install "$U/lark.t48app" >/dev/null && [ -e "$T/inst/lark" ] && pass "an address with no SHA-256" || fail "no sha"
    if app install "$U/none.t48app" >/dev/null 2>"$T/err"; then fail "installed what is not there"; fi
    grep -q "not found on the server" "$T/err" && pass "an address with nothing there" || fail "404: $(cat "$T/err")"
    app fetch "$U/lark.t48app" "$T/got.t48app" --sha256 "$lsha" && cmp -s "$T/got.t48app" "$T/www/lark.t48app" &&
        pass "fetch: downloaded, nothing more" || fail "fetch"
    if app fetch "$U/lark.t48app" "$T/got2.t48app" --sha256 "$bad" 2>/dev/null; then fail "fetch with the wrong SHA-256"; fi
    [ ! -e "$T/got2.t48app" ] && pass "fetch: the wrong SHA-256 and the download is deleted" || fail "fetch kept it"
    unset CURL_CA_BUNDLE
    # an added feed never updates an app installed from an address
    ./t48-config --config "$T/config" set feed url2 "file://$B/feeds/9/index.json"
    app list 2>/dev/null | grep "^lark " | grep -q " installed " && pass "an added feed's newer lark is no update for one from an address" ||
        fail "lark: $(app list 2>/dev/null | grep '^lark ')"
else
    echo "skip https: no openssl"
fi
echo "sideload: all passed"
