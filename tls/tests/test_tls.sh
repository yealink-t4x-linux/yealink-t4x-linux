#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# t48-tls against Python TLS servers (make check): a CA's certificate, a self-signed one, a pin, no checks,
# a wrong name, ALPN, TLS 1.3 only against a 1.2 server, a client certificate, a megabyte both ways, nothing
# listening, no such host, and an app's side through libt48.
O=${1:-build}
T=$(mktemp -d)
PIDS=
trap 'kill $PIDS 2>/dev/null; rm -rf "$T"' EXIT
fails=0 checks=0
check() { checks=$((checks + 1)); if eval "$2"; then :; else fails=$((fails + 1)); echo "FAIL: $1"; fi; }
H="$O/t48-tls"

# certificates: a CA and localhost's from it, a self-signed one, a client's from the CA
cd "$T" || exit 1
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout ca.key -out ca.pem -days 2 -subj /CN=test-ca 2>/dev/null
openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout srv.key -out srv.csr -subj /CN=localhost 2>/dev/null
printf "subjectAltName=DNS:localhost\n" > san
openssl x509 -req -in srv.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out srv.pem -days 2 -extfile san 2>/dev/null
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout self.key -out self.pem -days 2 -subj /CN=camera 2>/dev/null
openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout cli.key -out cli.csr -subj /CN=phone 2>/dev/null
openssl x509 -req -in cli.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out cli.pem -days 2 2>/dev/null
SELF_PIN=$(openssl x509 -in self.pem -outform der | sha256sum | cut -d' ' -f1)
cd - >/dev/null || exit 1
S=$(dirname "$0")/server.py
python3 "$S" 18441 "$T/srv.pem" "$T/srv.key" --alpn h2,http/1.1 > /dev/null 2>&1 &
PIDS="$PIDS $!"
python3 "$S" 18442 "$T/self.pem" "$T/self.key" > /dev/null 2>&1 &
PIDS="$PIDS $!"
python3 "$S" 18443 "$T/srv.pem" "$T/srv.key" --max12 > /dev/null 2>&1 &
PIDS="$PIDS $!"
python3 "$S" 18444 "$T/srv.pem" "$T/srv.key" --client-ca "$T/ca.pem" > /dev/null 2>&1 &
PIDS="$PIDS $!"
sleep 1

# run: the helper with these options, "hello" sent; the status line in $T/st, what came back in $T/out
run() { echo hello | "$H" --status 3 "$@" > "$T/out" 3> "$T/st"; echo $? > "$T/rc"; }

run --ca "$T/ca.pem" localhost 18441
check "the CA's certificate: ok, and the echo" 'grep -q "^ok TLSv1.3 " "$T/st" && [ "$(cat "$T/out")" = hello ] && [ "$(cat "$T/rc")" = 0 ]'
run localhost 18441 --ca /dev/null
check "a CA list with nothing in it: config" 'grep -q "^error config " "$T/st"'
run --ca "$T/self.pem" localhost 18441
check "not signed by a CA trusted: verify" 'grep -q "^error verify " "$T/st" && [ "$(cat "$T/rc")" = 3 ]'
run --ca "$T/ca.pem" --sni other.example 127.0.0.1 18441
check "the wrong name: verify" 'grep -q "^error verify " "$T/st"'
run --pin "$SELF_PIN" localhost 18442
check "a self-signed certificate, pinned: ok" 'grep -q "^ok .* $SELF_PIN$" "$T/st" && [ "$(cat "$T/out")" = hello ]'
run --pin "$(echo "$SELF_PIN" | sed 's/^./0/;s/^00/11/')" localhost 18442
check "another pin: refused" 'grep -q "^error pin " "$T/st" && [ ! -s "$T/out" ]'
run --insecure localhost 18442
check "no checks: ok, with its fingerprint to keep" 'grep -q "^ok .* $SELF_PIN$" "$T/st"'
run --ca "$T/ca.pem" --alpn h2 localhost 18441
check "ALPN: h2 chosen" 'grep -q "^ok TLSv1.3 [^ ]* h2 " "$T/st"'
run --ca "$T/ca.pem" --tls13 localhost 18443
check "TLS 1.3 only, against a 1.2 server: handshake" 'grep -q "^error handshake " "$T/st"'
run --ca "$T/ca.pem" localhost 18443
check "TLS 1.2: ok" 'grep -q "^ok TLSv1.2 " "$T/st"'
run --ca "$T/ca.pem" localhost 18444
check "a client certificate asked for, none given: refused" '! grep -q "^ok" "$T/st" || [ "$(cat "$T/out")" != hello ]'
run --ca "$T/ca.pem" --cert "$T/cli.pem" --key "$T/cli.key" localhost 18444
check "with the client certificate: ok" 'grep -q "^ok " "$T/st" && [ "$(cat "$T/out")" = hello ]'
run --ca "$T/ca.pem" localhost 18449
check "nothing listening: connect" 'grep -q "^error connect " "$T/st"'
run --ca "$T/ca.pem" no-such-host.invalid 443
check "no such host: resolve" 'grep -q "^error resolve " "$T/st"'
run --pin zz localhost 18442
check "a bad pin: usage" 'grep -q "^error usage " "$T/st" && [ "$(cat "$T/rc")" = 2 ]'
head -c 1048576 /dev/urandom > "$T/big"
"$H" --ca "$T/ca.pem" localhost 18441 < "$T/big" > "$T/bigout" 2>/dev/null
check "a megabyte there and back, the same" 'cmp -s "$T/big" "$T/bigout"'

# an app's side, through libt48: the helper found by T48_TLS
T48_TLS="$PWD/$H" "$O/tlsclient" localhost 18441 "$T/ca.pem" - "ping pong" > "$T/app"
check "libt48: ok, and the echo" 'grep -q "^helper yes" "$T/app" && grep -q "^ok TLSv1.3 " "$T/app" && grep -q "^back ping pong$" "$T/app"'
T48_TLS="$PWD/$H" "$O/tlsclient" localhost 18442 - - "x" > "$T/app"
check "libt48: a refusal says why" 'grep -q "^failed verify: " "$T/app"'
T48_TLS="$PWD/$H" "$O/tlsclient" localhost 18442 - "$SELF_PIN" "y" > "$T/app"
check "libt48: pinned" 'grep -q "^back y$" "$T/app"'
T48_TLS="$PWD/$H" "$O/tlsclient" localhost 18441 "$T/ca.pem" - "wrapped" wrap > "$T/app"
check "libt48: a connection the app made, taken over (t48_tls_wrap)" 'grep -q "^ok TLSv1.3 " "$T/app" && grep -q "^back wrapped$" "$T/app"'
env -u T48_TLS "$O/tlsclient" localhost 18441 "$T/ca.pem" - "z" > "$T/app"
check "libt48: no helper said" 'grep -q "^helper no" "$T/app" && grep -q "No TLS on this phone" "$T/app"'

# libt48's HTTP and WebSocket clients: plain, and through the helper with a pinned certificate
python3 "$(dirname "$0")/httpserver.py" 18450 "$T/self.pem" "$T/self.key" > /dev/null 2>&1 &
PIDS="$PIDS $!"
sleep 1
T48_TLS="$PWD/$H" "$O/httptest" 18450 "$SELF_PIN" > "$T/http"
check "libt48's HTTP and WebSocket clients ($(tail -1 "$T/http"))" 'tail -1 "$T/http" | grep -q " 0 failed"'
grep FAIL "$T/http"

echo "test_tls: $checks checks, $fails failed"
[ "$fails" = 0 ]
