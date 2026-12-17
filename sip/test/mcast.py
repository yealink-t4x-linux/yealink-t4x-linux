#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The checks of sip/test/mcast-test.sh: two baresip instances with t48mcast
(alice says 1000 Hz, bob 440 Hz into their microphones), driven over
t48ctrl, and this script listening to the group itself.

  mcast.py DIR        DIR holds alice/ and bob/ and the recordings
Exit 0 when every check passed."""
import math, os, socket, struct, sys, threading, time, wave
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ctrl import Ctrl

GROUP, PORT = "239.255.77.1", 47001         # G.726
GROUP2, PORT2 = "239.255.77.2", 47002       # G.711, from this script
fails = 0


def check(ok, what):
    global fails
    print(("  ok   " if ok else "  FAIL ") + what)
    if not ok:
        fails += 1


def mc_events(c, timeout):
    """t48mcast events (the param after "t48mcast,") until timeout"""
    def mine(e):
        return e and e.get("event") and e.get("type") == "MODULE" and \
            str(e.get("param", "")).startswith("t48mcast,")
    # events that came while a command waited for its answer come first
    # an event with no detail ends in a comma: "t48mcast,paused,"
    def what(e):
        return e["param"][len("t48mcast,"):].rstrip(",")
    out = [what(e) for e in c.events if mine(e)]
    c.events[:] = [e for e in c.events if not mine(e)]
    end = time.time() + timeout
    while time.time() < end:
        e = c._recv_one(end - time.time())
        if mine(e):
            out.append(what(e))
    return out


def wait_mc(c, prefix, timeout=5):
    """The first t48mcast event starting with prefix; those before it are
    dropped, those after it kept"""
    end = time.time() + timeout
    while time.time() < end:
        got = mc_events(c, 0.2)
        for i, p in enumerate(got):
            if p.startswith(prefix):
                c.events[:0] = [{"event": True, "type": "MODULE", "param": "t48mcast," + q}
                                for q in got[i + 1:]]
                return p
    return None


def cmd(c, line):
    name, _, prm = line.partition(" ")
    r = c.cmd(name, prm or None)
    return r.get("data", "")


def tone(path, hz):
    """Amplitude of hz in the recording, and its RMS, from 0.5 s in"""
    with wave.open(path) as w:
        rate, data = w.getframerate(), w.readframes(w.getnframes())
    s = struct.unpack("<%dh" % (len(data) // 2), data)
    s = [x for x in s[rate // 2:]]
    loud = [x for x in s if abs(x) > 300]
    if len(loud) < rate // 4:
        return 0.0, 0.0
    w = 2 * math.pi * hz / rate
    n = min(len(s), rate * 2)
    seg = s[:n]
    re_ = sum(x * math.cos(w * i) for i, x in enumerate(seg))
    im = sum(x * math.sin(w * i) for i, x in enumerate(seg))
    rms = math.sqrt(sum(x * x for x in seg) / len(seg))
    return 2 * math.hypot(re_, im) / len(seg), rms


class Sniffer(threading.Thread):
    """Every RTP packet on a group"""
    def __init__(self, group, port):
        super().__init__(daemon=True)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.bind(("", port))
        mreq = socket.inet_aton(group) + socket.inet_aton("0.0.0.0")
        self.s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
        self.s.settimeout(0.2)
        self.pkts, self.going = [], True

    def stop(self):
        self.going = False

    def run(self):
        while self.going:
            try:
                d, _ = self.s.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            if len(d) >= 12:
                self.pkts.append((d[1] >> 7, d[1] & 0x7f, struct.unpack(">H", d[2:4])[0],
                                  struct.unpack(">I", d[4:8])[0], struct.unpack(">I", d[8:12])[0],
                                  len(d) - 12))


def ulaw(x):
    """G.711 mu-law of one 16-bit sample"""
    sign = 0x80 if x < 0 else 0
    x = min(abs(x), 32635) + 0x84
    exp = 7
    while exp > 0 and not (x & (0x4000 >> (7 - exp))):
        exp -= 1
    mant = (x >> (exp + 3)) & 0x0f
    return ~(sign | exp << 4 | mant) & 0xff


def one_way(d, alice, bob, codec, pt, size, step, what):
    """alice talks in CODEC with payload type PT, bob listens and hears her
    tone; each 20 ms packet is SIZE bytes, its timestamp STEP on"""
    print(f"== {what}: alice talks, bob listens")
    sn = Sniffer(GROUP, PORT)
    sn.start()
    for c in (alice, bob):
        check(cmd(c, f"mcjoin {GROUP}:{PORT} {codec} {pt}") == "", f"{c.name} mcjoin {codec}")
        check((wait_mc(c, "joined") or "") == f"joined,{GROUP}:{PORT}", f"{c.name} joined event")
    check(cmd(alice, "mctalk on") == "", "alice mctalk on")
    check(wait_mc(alice, "talk,") == "talk,on", "alice talk,on event")
    rx = wait_mc(bob, "rx,start", 3)
    check(rx is not None, f"bob hears someone ({rx})")
    time.sleep(3)
    st = cmd(alice, "mcstatus")
    check("talking" in st and f"{codec} {pt}" in st, f"alice mcstatus: {st}")
    cmd(alice, "mctalk off")
    check(wait_mc(bob, "rx,stop", 2) == "rx,stop", "bob: nobody talks after alice stops")
    sn.stop()
    sent = [p for p in sn.pkts if p[1] == pt]
    check(len(sent) >= 120, f"{len(sent)} {what} packets on the group (want 3 s, 150)")
    if sent:
        check(all(p[5] == size for p in sent), f"each carries {size} bytes: 20 ms of {what}")
        check(sent[0][0] == 1 and not any(p[0] for p in sent[1:]), "the marker on the first only")
        steps = {(b[3] - a[3]) & 0xffffffff for a, b in zip(sent, sent[1:])}
        seqs = {(b[2] - a[2]) & 0xffff for a, b in zip(sent, sent[1:])}
        check(steps == {step} and seqs == {1}, f"timestamps step {step}, sequence by 1 ({steps}, {seqs})")
        check(len({p[4] for p in sent}) == 1, "one SSRC")
    # bob's recording is finished when his player closes
    cmd(bob, "mcleave")
    wait_mc(bob, "left")
    cmd(alice, "mcleave")
    wait_mc(alice, "left")
    amp, rms = tone(f"{d}/bob-heard.wav", 1000)
    amp_other, _ = tone(f"{d}/bob-heard.wav", 440)
    check(amp > 1500 and amp > 5 * amp_other, f"bob heard alice's 1000 Hz (amplitude {amp:.0f}, rms {rms:.0f})")


def main():
    d = sys.argv[1]
    alice, bob = Ctrl("alice", f"{d}/alice/run/ctrl.sock"), Ctrl("bob", f"{d}/bob/run/ctrl.sock")
    alice.events, bob.events = [], []

    for codec, pt, size, step, what in (("G726-32", 115, 80, 160, "G.726"),
                                        ("BV32", 117, 80, 320, "BroadVoice32"),
                                        ("BV16", 118, 40, 160, "BroadVoice16")):
        one_way(d, alice, bob, codec, pt, size, step, what)
    for c in (alice, bob):
        cmd(c, f"mcjoin {GROUP}:{PORT} G726-32 115")
        wait_mc(c, "joined")

    print("== half duplex: whoever talks hears nothing")
    cmd(bob, "mctalk on")
    wait_mc(bob, "talk,on")
    cmd(alice, "mctalk on")
    wait_mc(alice, "talk,on")
    heard = [p for p in mc_events(bob, 1.5) if p.startswith("rx,start")]
    check(not heard, "bob, talking, hears nothing of alice")
    cmd(bob, "mctalk off")
    check(wait_mc(bob, "rx,start", 2) is not None, "bob hears alice once he stops")
    cmd(alice, "mctalk off")
    wait_mc(bob, "rx,stop", 2)

    print("== G.711 from elsewhere")
    check(cmd(alice, f"mcjoin {GROUP2}:{PORT2} PCMU") == "", "alice mcjoin PCMU, its own payload type")
    wait_mc(alice, "joined")
    tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    tx.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 1)
    ssrc = 0x1234abcd
    for k in range(50):
        pay = bytes(ulaw(int(8000 * math.sin(2 * math.pi * 440 * (k * 160 + i) / 8000))) for i in range(160))
        hdr = struct.pack(">BBHII", 0x80, (0x80 if k == 0 else 0) | 0, k, k * 160, ssrc)
        tx.sendto(hdr + pay, (GROUP2, PORT2))
        time.sleep(0.02)
    rx = wait_mc(alice, "rx,start", 2)
    check(rx is not None and rx.startswith("rx,start,1234abcd"), f"alice hears the stream ({rx})")

    print("== a call pauses it")
    cmd(alice, f"mcjoin {GROUP}:{PORT} G726-32 115")
    wait_mc(alice, "joined")
    alice.cmd("dial", "sip:bob@127.0.0.1:5082")
    check(wait_mc(alice, "paused") == "paused", "alice paused by her call")
    check(wait_mc(bob, "paused") == "paused", "bob paused by the call coming in")
    r = cmd(alice, "mctalk on")
    check("in a call" in r, f"no talking in a call ({r})")
    check("paused" in cmd(bob, "mcstatus"), "bob mcstatus says paused")
    alice.cmd("hangup")
    check(wait_mc(alice, "resumed") == "resumed", "alice resumed when the call ends")
    check(wait_mc(bob, "resumed") == "resumed", "bob resumed")

    print("== leaving, and what is refused")
    check("not an IPv4 multicast" in cmd(alice, "mcjoin 10.0.0.1:5000 PCMU"), "a unicast address is refused")
    check("no codec" in cmd(alice, f"mcjoin {GROUP}:{PORT} NOSUCH 99"), "an unknown codec is refused")
    check("needs a payload type" in cmd(alice, f"mcjoin {GROUP}:{PORT} G726-32"), "a dynamic codec needs a payload type")
    cmd(alice, "mcleave")
    check((wait_mc(alice, "left") or "") == f"left,{GROUP}:{PORT}", "alice left")
    check(cmd(alice, "mcstatus") == "none", "mcstatus: none")
    check("not listening" in cmd(alice, "mctalk on"), "no talking without a group")

    print("failures: %d" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
