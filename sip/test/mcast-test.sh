#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Multicast push-to-talk (t48mcast): two baresip instances on one group,
# G.726, BroadVoice32 and BroadVoice16 one way, half duplex in G.726, a
# G.711 stream from elsewhere, a call pausing it. No registrar: the accounts do not register, and the call goes
# straight to the other instance. The checks are in mcast.py.
#
#   sip/test/mcast-test.sh       in the sip/Dockerfile container, after
#                                TARGET=host sip/build.sh
set -e
SIP=$(cd "$(dirname "$0")/.." && pwd)
T=${T:-$HOME/src-build/t48s}
BARESIP=${HOST_BARESIP:-$T/sip-host/bin/baresip}
W=/tmp/t48-mcast-test
rm -rf $W && mkdir -p $W

PIDS=
cleanup() { kill $PIDS 2>/dev/null || true; }
trap cleanup EXIT

# instance NAME PORT SOURCE
instance() {
    d=$W/$1
    mkdir -p $d
    sed -e "s|^sip_listen.*|sip_listen\t\t127.0.0.1:$2|" \
        -e "s|^rtp_ports.*|rtp_ports\t\t$(( ($2 - 5080) * 1000 + 30000 ))-$(( ($2 - 5080) * 1000 + 30099 ))|" \
        -e "s|^audio_source.*|audio_source\t\t$3|" \
        -e "s|^audio_player.*|audio_player\t\taufile,$W/$1-heard.wav|" \
        "$SIP/config/config" > $d/config.in
    printf 'net_interface\t\t127.0.0.1\n' >> $d/config.in
    printf 'user=%s\npassword=unused\ndomain=127.0.0.1\nregister_seconds=0\n' "$1" > $d/sip
    printf '#!/bin/sh\nexec %s "$@"\n' "$BARESIP" > $d/baresip
    chmod +x $d/baresip
    T48_SIP_SETTINGS=$d/sip T48_SIP_CONFIG=$d/config.in T48_SIP_RUN=$d/run BARESIP=$d/baresip \
        "$SIP/t48-sip" -c >$d/log 2>&1 &
    PIDS="$PIDS $!"
}

instance alice 5081 ausine,1000
instance bob 5082 ausine,440
sleep 2
if python3 "$SIP/test/mcast.py" $W; then
    echo "PASS mcast"
else
    echo "FAIL mcast"
    grep -h "t48mcast" $W/alice/log $W/bob/log | sort -u | sed 's/^/  log: /' | head -20
    exit 1
fi
