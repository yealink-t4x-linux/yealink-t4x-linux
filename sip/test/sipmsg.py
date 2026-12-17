#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The checks of sip/test/sipmsg-test.sh: a SIP server on 127.0.0.1:5090
(this script) and one baresip, whose owner account (alice) registers here.
Over t48ctrl the test gives an app two accounts (as two headsets would
be), the server NOTIFYs them, they send requests, and the app's accounts
go again. The server challenges each first REGISTER and each first request
of an account, to see authentication used.

  sipmsg.py DIR       DIR holds phone/
  sipmsg.py DIR alone the same baresip with no owner account, started for
                      an app's accounts (issue #126): one is added and registers
Exit 0 when every check passed."""
import os, random, re, socket, sys, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ctrl import Ctrl

SERVER = ("127.0.0.1", 5090)
PHONE = ("127.0.0.1", 5091)
fails = 0


def check(ok, what):
    global fails
    print(("  ok   " if ok else "  FAIL ") + what)
    if not ok:
        fails += 1


def parse(data):
    head, _, body = data.decode(errors="replace").partition("\r\n\r\n")
    lines = head.split("\r\n")
    h = {}
    for line in lines[1:]:
        k, _, v = line.partition(":")
        h.setdefault(k.strip().lower(), []).append(v.strip())
    return lines[0], h, body


class Server(threading.Thread):
    """A registrar and the far end of requests, all on one UDP socket"""
    def __init__(self):
        super().__init__(daemon=True)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(SERVER)
        self.s.settimeout(0.2)
        self.contacts = {}       # user -> contact URI
        self.registers = []      # (user, expires, authorised)
        self.requests = []       # (method, headers, body, authorised)
        self.answers = {}        # call-id -> status line, for requests we send
        self.challenged = set()  # call-ids challenged once
        self.going = True

    def reply(self, data, code, reason, extra="", addr=None):
        first, h, _ = parse(data)
        out = "SIP/2.0 %d %s\r\n" % (code, reason)
        for k in ("via", "from", "to", "call-id", "cseq"):
            for v in h.get(k, []):
                if k == "to" and "tag=" not in v:
                    v += ";tag=srv%04x" % random.getrandbits(16)
                out += "%s: %s\r\n" % (k.title(), v)
        out += extra + "Content-Length: 0\r\n\r\n"
        self.s.sendto(out.encode(), addr)

    def run(self):
        while self.going:
            try:
                data, addr = self.s.recvfrom(65536)
            except socket.timeout:
                continue
            first, h, body = parse(data)
            if first.startswith("SIP/2.0"):
                self.answers[h["call-id"][0]] = first
                continue
            method = first.split()[0]
            cid = h["call-id"][0]
            authed = "authorization" in h
            if not authed and cid not in self.challenged:
                self.challenged.add(cid)
                self.reply(data, 401, "Unauthorized", 'WWW-Authenticate: Digest realm="test", '
                           'nonce="%08x", algorithm=MD5\r\n' % random.getrandbits(32), addr)
                continue
            user = re.search(r"sip:([^@>;]+)@", h["from"][0]).group(1)
            if method == "REGISTER":
                c = h.get("contact", [""])[0]
                exp = int(h.get("expires", ["3600"])[0])
                m = re.search(r";expires=(\d+)", c)
                if m:
                    exp = int(m.group(1))
                if c and c != "*":
                    self.contacts[user] = re.search(r"<([^>]+)>", c).group(1)
                self.registers.append((user, exp, authed))
                self.reply(data, 200, "OK", ("Contact: %s\r\n" % c) if c and c != "*" else "", addr)
            elif method == "ACK":
                continue
            elif method == "INVITE":
                # an app's call: kept, and turned away, so that it ends by itself
                self.requests.append((method, h, body, authed))
                self.reply(data, 486, "Busy Here", "", addr)
            else:
                self.requests.append((method, h, body, authed))
                self.reply(data, 202 if method == "NOTIFY" else 200,
                           "Accepted" if method == "NOTIFY" else "OK", "", addr)

    def notify(self, user, event, body, ctype="application/test+xml", totag=False):
        """A NOTIFY outside any dialog to user's registered contact; its answer"""
        uri = self.contacts[user]
        cid = "%016x@srv" % random.getrandbits(64)
        msg = ("NOTIFY %s SIP/2.0\r\nVia: SIP/2.0/UDP %s:%d;branch=z9hG4bK%08x;rport\r\n"
               "Max-Forwards: 70\r\nFrom: <sip:server@127.0.0.1>;tag=s%04x\r\nTo: <sip:%s@127.0.0.1>%s\r\n"
               "Call-ID: %s\r\nCSeq: 1 NOTIFY\r\nEvent: %s\r\nContent-Type: %s\r\n"
               "Content-Length: %d\r\n\r\n%s") % (
            uri, SERVER[0], SERVER[1], random.getrandbits(32), random.getrandbits(16), user,
            ";tag=x1" if totag else "", cid, event, ctype, len(body.encode()), body)
        host, port = re.search(r"@([^:;>]+):(\d+)", uri).groups()
        self.s.sendto(msg.encode(), (host, int(port)))
        end = time.time() + 3
        while time.time() < end and cid not in self.answers:
            time.sleep(0.05)
        return self.answers.get(cid, "no answer")


def events(c, kind, timeout=3, whole=False):
    """t48sipmsg events of a kind (the param after "t48sipmsg,KIND,"), or the
    events themselves"""
    out, end = [], time.time() + timeout
    pre = "t48sipmsg,%s," % kind
    for e in list(c.events):
        if str(e.get("param", "")).startswith(pre):
            out.append(e if whole else e["param"][len(pre):])
            c.events.remove(e)
    while time.time() < end and not out:
        e = c._recv_one(end - time.time())
        if e and e.get("event"):
            if str(e.get("param", "")).startswith(pre):
                out.append(e if whole else e["param"][len(pre):])
            else:
                c.events.append(e)
    return out


def drain(c, timeout=0.5):
    """every event so far"""
    end = time.time() + timeout
    while time.time() < end:
        e = c._recv_one(end - time.time())
        if e and e.get("event"):
            c.events.append(e)
    out, c.events[:] = list(c.events), []
    return out


def main():
    d = sys.argv[1]
    srv = Server()
    srv.start()
    for _ in range(50):          # baresip may still be starting
        try:
            ph = Ctrl("phone", f"{d}/phone/run/ctrl.sock")
            break
        except OSError:
            time.sleep(0.1)
    else:
        raise SystemExit("no control socket")
    ph.events = []
    time.sleep(1.5)
    check("alice" in srv.contacts, "the owner's account registered")

    print("== an app's accounts: two headsets")
    line = "<sip:%s@127.0.0.1:5090;transport=udp>;auth_pass=pw;regint=60;answermode=manual"
    r = ph.cmd("sipacct_add", "headset " + line % "hs1" + ";contact_params=line=1,x-test=a")
    check(r["ok"] and r["data"] == "sip:hs1@127.0.0.1:5090", f"add hs1: {r['data']}")
    r = ph.cmd("sipacct_add", "headset " + line % "hs2")
    check(r["ok"] and r["data"] == "sip:hs2@127.0.0.1:5090", f"add hs2: {r['data']}")
    time.sleep(1.5)
    check("hs1" in srv.contacts and "hs2" in srv.contacts, "both registered")
    check(srv.contacts.get("hs1", "").endswith(";line=1;x-test=a") and ";" not in srv.contacts.get("hs2", ";"),
          f"hs1's contact has its parameters, hs2's none ({srv.contacts.get('hs1')}, {srv.contacts.get('hs2')})")
    regs = {e.get("accountaor"): e.get("app") for e in drain(ph) if e.get("type") == "REGISTER_OK"}
    check(regs.get("sip:hs1@127.0.0.1:5090") == "headset" and regs.get("sip:hs2@127.0.0.1:5090") == "headset" and
          regs.get("sip:alice@127.0.0.1:5090") is None, f"their events say whose they are ({regs})")
    late = Ctrl("late", f"{d}/phone/run/ctrl.sock")
    late.events = []
    caught = {e.get("accountaor"): e.get("app") for e in drain(late) if e.get("type") == "REGISTER_OK"}
    check(caught.get("sip:hs1@127.0.0.1:5090") == "headset" and caught.get("sip:alice@127.0.0.1:5090", "x") is None,
          "and so do a new client's caught-up ones; the owner's say nothing")
    check(any(u == "hs1" and a for u, _, a in srv.registers), "hs1 registered with its password")
    r = ph.cmd("sipacct_list", "headset")
    check(r["data"].count("registered") == 2 and "unregistered" not in r["data"], "sipacct_list: both registered")
    r = ph.cmd("sipacct_add", "headset " + line % "hs1")
    check(not r["ok"] and "already an account" in r["data"], "the same account twice is refused")
    r = ph.cmd("sipacct_add", "other <sip:alice@127.0.0.1:5090>;regint=0")
    check(not r["ok"] and "already an account" in r["data"], "the owner's account is refused")
    r = ph.cmd("sipacct_add", "Bad/Id " + line % "hs3")
    check(not r["ok"] and "not an app id" in r["data"], "a bad app id is refused")
    r = ph.cmd("sipacct_add", "headset " + (line % "hs3") + ";t48app=other")
    check(not r["ok"] and "not an account line" in r["data"], "a line that names an app itself is refused")

    print("== NOTIFY from the server")
    body = '<?xml version="1.0"?>\r\n<info xmlns="urn:test">\r\n<item>3</item>, with a comma\r\n</info>\r\n'
    ans = srv.notify("hs2", "test-info", body)
    check(ans.startswith("SIP/2.0 200"), f"hs2's NOTIFY answered 200 ({ans})")
    ev = events(ph, "notify", whole=True)
    want = "t48sipmsg,notify,sip:hs2@127.0.0.1:5090,test-info,application/test+xml," + body
    check([e["param"] for e in ev] == [want], "passed on: account, event, type and the whole body")
    check([e.get("app") for e in ev] == ["headset"], "for the app whose account it is")
    ans = srv.notify("alice", "test-info", body)
    # baresip's own answer: no Subscription-State, no subscription
    check(ans.startswith("SIP/2.0 4"), f"the owner's account: refused as before ({ans})")
    check(not events(ph, "notify", 1), "and not passed on")
    ans = srv.notify("hs1", "test-info", body, totag=True)
    check(not ans.startswith("SIP/2.0 200"), f"one in a dialog is not taken ({ans})")

    print("== requests from an app's account")
    r = ph.cmd("sipreq", "t1 sip:hs1@127.0.0.1:5090 NOTIFY sip:server@127.0.0.1:5090\n"
               "Event: test-status\nContent-Type: application/test+xml\nContent-Length: 999\n"
               "Contact: <sip:someone@192.0.2.1>\n\n<s>talk</s>\n")
    check(r["ok"] and r["data"] == "", f"sipreq NOTIFY ({r['data']})")
    ev = events(ph, "response", 5)
    check(ev == ["t1,202,Accepted"], f"its answer: {ev}")
    got = [q for q in srv.requests if q[0] == "NOTIFY"]
    check(len(got) == 1, "the server has it once")
    if got:
        m, h, b, authed = got[0]
        check(authed, "sent again with the password after the challenge")
        check(h.get("event") == ["test-status"] and h.get("content-type") == ["application/test+xml"],
              "with the app's headers")
        c = h.get("contact", [])
        check(len(c) == 1 and c[0].startswith("<sip:hs1@127.0.0.1:5091"),
              f"and one Contact, the account's, not the app's ({c})")
        check(b == "<s>talk</s>\n" and h.get("content-length") == [str(len(b))],
              "and the body, with its own Content-Length")
        check("hs1@" in h["from"][0], "from the app's account")
    r = ph.cmd("sipreq", "t2 sip:hs1@127.0.0.1:5090 INVITE sip:server@127.0.0.1:5090\n\n")
    check(not r["ok"] and "not allowed" in r["data"], "INVITE is not for sipreq")
    r = ph.cmd("sipreq", "t3 sip:alice@127.0.0.1:5090 MESSAGE sip:server@127.0.0.1:5090\n\nhi")
    check(not r["ok"] and "no app account" in r["data"], "the owner's account cannot send")
    # bigger than t48ctrl took before (1 kB a command, 4 kB a message)
    big = "x" * 6000
    r = ph.cmd("sipreq", "t4 sip:hs1@127.0.0.1:5090 MESSAGE sip:server@127.0.0.1:5090\n"
               "Content-Type: text/plain\n\n" + big)
    ev = events(ph, "response", 5)
    got = [q for q in srv.requests if q[0] == "MESSAGE"]
    check(r["data"] == "" and ev == ["t4,200,OK"] and got and got[-1][2] == big,
          "a 6000-byte body goes whole")
    r = ph.cmd("sipreq", "t5 sip:hs1@127.0.0.1:5090 MESSAGE sip:server@127.0.0.1:5090\n"
               "Content-Type: text/plain\n\n" + "x" * 9000)
    check(not r["ok"] and r["data"] == "too big", "more than 8 kB is refused")

    print("== a call from an app's account, with its headers")
    r = ph.cmd("sipdial", "sip:hs1@127.0.0.1:5090 sip:menu@127.0.0.1:5090\nCall-Info: x=2\nX-Test: two words\n")
    check(r["ok"] and r["data"], f"sipdial answers the call's id ({r['data']})")
    time.sleep(1.5)
    inv = [q for q in srv.requests if q[0] == "INVITE"]
    check(inv and inv[-1][1].get("call-info") == ["x=2"] and inv[-1][1].get("x-test") == ["two words"],
          f"the INVITE has them ({inv[-1][1].get('call-info') if inv else None})")
    r = ph.cmd("sipdial", "sip:hs1@127.0.0.1:5090 sip:menu@127.0.0.1:5090\nContact: <sip:x@192.0.2.1>\n")
    check(not r["ok"] and "not an app's header" in r["data"], f"one of the INVITE's own is refused ({r['data']})")
    r = ph.cmd("sipdial", "sip:alice@127.0.0.1:5090 sip:menu@127.0.0.1:5090\n")
    check(not r["ok"] and "no app account" in r["data"], "not from the owner's account")
    n = len(inv)
    r = ph.cmd("sipdial", "sip:hs1@127.0.0.1:5090 sip:menu@127.0.0.1:5090")
    time.sleep(1.5)
    inv = [q for q in srv.requests if q[0] == "INVITE"]
    check(r["ok"] and len(inv) == n + 1 and "call-info" not in inv[-1][1] and "x-test" not in inv[-1][1],
          "the next call has none of them")

    print("== the app ends")
    r = ph.cmd("sipacct_del", "sip:alice@127.0.0.1:5090")
    check(not r["ok"] and "no app account" in r["data"], "sipacct_del will not take the owner's account")
    n = len(srv.registers)
    ph.cmd("sipacct_clear", "headset")
    time.sleep(1.5)
    gone = {u for u, e, _ in srv.registers[n:] if e == 0}
    check(gone == {"hs1", "hs2"}, f"both unregister ({sorted(gone)})")
    r = ph.cmd("sipacct_list", "headset")
    check(r["data"] == "", "none left")
    r = ph.cmd("reginfo")
    check("alice" in r["data"] and "OK" in r["data"], "the owner's account is still registered")
    # without an app's id, every app's go: the shell starting again does that
    ph.cmd("sipacct_add", "headset " + line % "hs1")
    ph.cmd("sipacct_add", "other " + line % "hs3")
    r = ph.cmd("sipacct_clear")
    r = ph.cmd("sipacct_list")
    check(r["ok"] and r["data"] == "", "sipacct_clear without an app clears every app's")
    r = ph.cmd("reginfo")
    check("alice" in r["data"] and "OK" in r["data"], "and not the owner's")
    srv.contacts.pop("hs2", None)

    print("failures: %d" % fails)
    return 1 if fails else 0


def alone():
    """baresip with no account of the phone's: an app's account registers"""
    d = sys.argv[1]
    srv = Server()
    srv.start()
    for _ in range(50):
        try:
            ph = Ctrl("phone", f"{d}/phone/run/ctrl.sock")
            break
        except OSError:
            time.sleep(0.1)
    else:
        raise SystemExit("no control socket: t48-sip did not start baresip")
    ph.events = []
    print("== no account of the phone's: an app's account")
    r = ph.cmd("reginfo")
    check(r["ok"] and "alice" not in r["data"], "the phone has no account")
    line = "<sip:hs1@127.0.0.1:5090;transport=udp>;auth_pass=pw;regint=60;answermode=manual"
    r = ph.cmd("sipacct_add", "headset " + line)
    check(r["ok"] and r["data"] == "sip:hs1@127.0.0.1:5090", f"add hs1: {r['data']}")
    time.sleep(1.5)
    check("hs1" in srv.contacts, "hs1 registered")
    check(any(u == "hs1" and a for u, _, a in srv.registers), "with its password")
    n = len(srv.registers)
    ph.cmd("sipacct_clear", "headset")
    time.sleep(1.5)
    check(any(u == "hs1" and e == 0 for u, e, _ in srv.registers[n:]), "and unregisters when the app ends")
    print("failures: %d" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(alone() if sys.argv[2:] == ["alone"] else main())
