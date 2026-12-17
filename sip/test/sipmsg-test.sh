#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# An app's own SIP accounts (t48sipmsg): added and registered, NOTIFYs
# from their server passed on, requests sent from them, all gone when the
# app ends; the owner's account untouched throughout. Then a phone with no
# account of its own: t48-sip stops, unless an app holds one (issue #126),
# when baresip starts with none and the app's registers. The server is
# sipmsg.py, which also holds the checks.
#
#   sip/test/sipmsg-test.sh      in the sip/Dockerfile container, after
#                                TARGET=host sip/build.sh
set -e
SIP=$(cd "$(dirname "$0")/.." && pwd)
T=${T:-$HOME/src-build/t48s}
BARESIP=${HOST_BARESIP:-$T/sip-host/bin/baresip}
W=/tmp/t48-sipmsg-test
rm -rf $W && mkdir -p $W/phone
d=$W/phone

sed -e "s|^sip_listen.*|sip_listen\t\t127.0.0.1:5091|" \
    -e "s|^rtp_ports.*|rtp_ports\t\t31000-31099|" \
    "$SIP/config/config" > $d/config.in
printf 'net_interface\t\t127.0.0.1\n' >> $d/config.in
printf 'user=alice\npassword=pw\ndomain=127.0.0.1:5090\nregister_seconds=60\n' > $d/sip
printf '#!/bin/sh\nexec %s "$@"\n' "$BARESIP" > $d/baresip
chmod +x $d/baresip

# the server first, so the owner's account registers at once
python3 "$SIP/test/sipmsg.py" $W > $W/checks.log 2>&1 &
CHECKS=$!
sleep 0.5
T48_SIP_SETTINGS=$d/sip T48_SIP_CONFIG=$d/config.in T48_SIP_RUN=$d/run BARESIP=$d/baresip \
    "$SIP/t48-sip" -c >$d/log 2>&1 &
PHONE=$!
trap 'kill $PHONE $CHECKS 2>/dev/null || true' EXIT

ok=0
wait $CHECKS && ok=1
cat $W/checks.log
if [ $ok = 1 ]; then
    echo "PASS sipmsg"
else
    echo "FAIL sipmsg"
    grep -h "t48sipmsg\|warning\|error" $d/log | sort -u | sed 's/^/  log: /' | head -20
    exit 1
fi
kill $PHONE 2>/dev/null || true
wait $PHONE 2>/dev/null || true

# no account of the phone's: t48-sip stops, unless an app holds one
rm -f $d/sip
if T48_SIP_SETTINGS=$d/sip T48_SIP_CONFIG=$d/config.in T48_SIP_RUN=$d/run T48_SIP_APPS=$W/app-accounts \
        BARESIP=$d/baresip "$SIP/t48-sip" -c >$d/log 2>&1; then
    echo "FAIL sipmsg-alone: t48-sip started with no account and no app's"; exit 1
fi
grep -q "no usable account" $d/log || { echo "FAIL sipmsg-alone: $(cat $d/log)"; exit 1; }
echo headset > $W/app-accounts
python3 "$SIP/test/sipmsg.py" $W alone > $W/checks.log 2>&1 &
CHECKS=$!
sleep 0.5
T48_SIP_SETTINGS=$d/sip T48_SIP_CONFIG=$d/config.in T48_SIP_RUN=$d/run T48_SIP_APPS=$W/app-accounts \
    BARESIP=$d/baresip "$SIP/t48-sip" -c >$d/log 2>&1 &
PHONE=$!
ok=0
wait $CHECKS && ok=1
cat $W/checks.log
if [ $ok = 1 ] && grep -q "started for an app's accounts (headset)" $d/log; then
    echo "PASS sipmsg-alone"
else
    echo "FAIL sipmsg-alone"
    sed 's/^/  log: /' $d/log | head -20
    exit 1
fi
