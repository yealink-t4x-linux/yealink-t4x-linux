#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# IP multicast in the phone's kernel configuration (issue 127), on QEMU's versatilepb
# machine as qemu-test.sh boots it, with the board's SMC91C111 on QEMU's user network.
# The root filesystem is one program, igmp-init.c, built with the kernel's own nolibc:
# it joins 239.1.2.3 on eth0 and prints /proc/net/igmp. QEMU records what eth0 sends
# (filter-dump), and the test looks there for the IGMP report of that group, and in
# /proc/net/igmp for the group on eth0. It proves the configuration, not the phone's
# own Ethernet driver.
#   sh kernel6/qemu-igmp-test.sh WORKDIR     (in the t48s-kbuild6 container: needs qemu-system-arm)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=$(mkdir -p "${1:-.}" && cd "${1:-.}" && pwd)
CROSS=${CROSS_COMPILE:-arm-linux-gnueabi-}
KVER=$(sed -n 's/^KVER=//p' "$HERE/build.sh")
KSHA=$(sed -n 's/^KSHA=//p' "$HERE/build.sh")
T="$WORK/igmp-test"
rm -rf "$T" && mkdir -p "$T"

# nolibc, from the kernel source build.sh downloads and checks; the kernel's headers are
# the cross compiler's (linux-libc-dev for ARM)
[ -f "$WORK/linux-$KVER.tar.xz" ] || curl -fsSL -o "$WORK/linux-$KVER.tar.xz" "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$KVER.tar.xz"
echo "$KSHA  $WORK/linux-$KVER.tar.xz" | sha256sum -c - >/dev/null
tar -C "$T" -xf "$WORK/linux-$KVER.tar.xz" "linux-$KVER/tools/include/nolibc"
"${CROSS}gcc" -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-asynchronous-unwind-tables \
    -I "$T/linux-$KVER/tools/include/nolibc" -include nolibc.h -o "$T/init" "$HERE/igmp-init.c" -lgcc

# a root filesystem of /init alone
python3 - "$T/init" "$T/rootfs.cpio" <<'EOF'
import sys
def entry(ino, name, mode, body=b""):
    name = name.encode() + b"\0"
    rec = ("070701" + "".join("%08X" % v for v in (ino, mode, 0, 0, 1, 0, len(body), 0, 0, 0, 0, len(name), 0))).encode() + name
    rec += b"\0" * (-len(rec) % 4)
    return rec + body + b"\0" * (-len(body) % 4)
out = entry(1, "init", 0o100755, open(sys.argv[1], "rb").read()) + entry(0, "TRAILER!!!", 0)
open(sys.argv[2], "wb").write(out)
EOF

printf 'CONFIG_NET_VENDOR_SMSC=y\nCONFIG_SMC91X=y\n' > "$T/net.config"
ROOTFS="$T/rootfs.cpio" DTS=qemu-versatilepb-test DEBUG=0 USB=0 OUT=zImage-igmp EXTRA_CONFIG="$T/net.config" \
    AUTHORIZED_KEYS=/dev/null sh "$HERE/build.sh" "$WORK" > "$T/build.log" 2>&1 || { tail -n 30 "$T/build.log"; exit 1; }
grep -q '^CONFIG_IP_MULTICAST=y' "$WORK/build-qemu-versatilepb-test/.config" || { echo "qemu-igmp-test: CONFIG_IP_MULTICAST is not in the build" >&2; exit 1; }

LOG="$T/qemu.log"
timeout 60 qemu-system-arm -M versatilepb -cpu arm1176 -m 128 -nographic -no-reboot \
    -netdev user,id=n0 -net nic,model=smc91c111,netdev=n0 -object filter-dump,id=f0,netdev=n0,file="$T/eth0.pcap" \
    -device loader,file="$WORK/zImage-igmp",addr=0x00408000,cpu-num=0,force-raw=on > "$LOG" 2>&1 || true
sed -n '/^igmp-init:/p; /^IGMP-BEGIN/,/^IGMP-END/p' "$LOG" | tr -d '\r'

fail() { echo "qemu-igmp-test: FAILED: $1" >&2; tail -n 30 "$LOG"; exit 1; }
grep -aq "igmp-init: joined 239.1.2.3" "$LOG" || fail "the join"
# /proc/net/igmp: eth0, and the group as the kernel prints it (239.1.2.3, little-endian: 030201EF)
sed -n '/^IGMP-BEGIN/,/^IGMP-END/p' "$LOG" | tr -d '\r' | grep -q "eth0" || fail "eth0 is not in /proc/net/igmp"
sed -n '/^IGMP-BEGIN/,/^IGMP-END/p' "$LOG" | tr -d '\r' | grep -q "030201EF" || fail "239.1.2.3 is not in /proc/net/igmp"
# the report on the wire, from 10.0.2.15: IGMPv3 (to 224.0.0.22, the group in a record) or v1/v2 (to the group)
python3 - "$T/eth0.pcap" <<'EOF' || fail "no IGMP report of 239.1.2.3 left eth0"
import struct, sys
d = open(sys.argv[1], "rb").read()
off, found = 24, []
while off + 16 <= len(d):
    incl = struct.unpack("<I", d[off + 8:off + 12])[0]
    pkt, off = d[off + 16:off + 16 + incl], off + 16 + incl
    if len(pkt) < 34 or pkt[12:14] != b"\x08\x00":
        continue
    ip = pkt[14:]
    if ip[9] != 2 or ip[12:16] != bytes([10, 0, 2, 15]):
        continue
    g = ip[(ip[0] & 15) * 4:]
    if g[0] == 0x22:
        n, p = struct.unpack(">H", g[6:8])[0], 8
        for _ in range(n):
            aux, ns = g[p + 1], struct.unpack(">H", g[p + 2:p + 4])[0]
            found.append(("IGMPv3 report to %d.%d.%d.%d, record type %d for" % (*ip[16:20], g[p]), bytes(g[p + 4:p + 8])))
            p += 8 + 4 * ns + 4 * aux
    elif g[0] in (0x12, 0x16):
        found.append(("IGMPv%d report to %d.%d.%d.%d for" % (1 if g[0] == 0x12 else 2, *ip[16:20]), bytes(g[4:8])))
for what, grp in found:
    print("%s %d.%d.%d.%d" % (what, *grp))
sys.exit(0 if any(grp == bytes([239, 1, 2, 3]) for _, grp in found) else 1)
EOF
echo "qemu-igmp-test: passed"
