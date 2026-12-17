# SPDX-License-Identifier: AGPL-3.0-or-later
"""fakesip.py SOCKET [AOR...]: stands in for baresip's control socket in the small-screen tests,
so that the call screens can be reached with no SIP service. Every account is registered. A
call that is dialled rings for a second and a half and is answered. A line written to
SOCKET.cmd is done and the file removed:
    incoming NUMBER [NAME]    a call comes in
    secure                    every call's audio is now SRTP (CALL_MENC, issue #78)
    refuse REASON...          the next call dialled is refused with that reason, as baresip gives it
    register AOR              that account is registered too
    tls GROUP [AUTH...]       registrations and calls are over TLS with that key exchange and server
                              authentication, ML-DSA-65 if none is named (tlsgroup, tlsauth, tlspq:
                              docs/sip.md#quantum-safe); every account registers again
    pqrefused WHY...          t48pq refuses the first account's server, for WHY (a group, or "server
                              RSA-2048"): the account's registration fails, and so does the next
                              call dialled
    limited                   t48pq says the call up cannot be held or transferred
    unsafe                    t48pq says the call's keys went over UDP: no longer quantum-safe
    transfer NUMBER           the far end transfers us: baresip's new call to NUMBER, plain RTP
                              over no TLS, takes the place of the one up
    e2e WHAT [DETAIL]         t48e2e says WHAT about every call (docs/e2e.md): e2e GROUP, classic
                              PROTO, sas CODE, key_changed, verified HOW, sas_failed WHY,
                              refused WHY (and the call ends); _ in DETAIL is a space
    e2erefuse WHY             t48e2e refuses the next call dialled before it is made (an account
                              event, then the dial fails), as with no seeded random numbers
    identity HEX|none         this phone's identity fingerprint (e2e_identity)
    key CONTACT FP WHEN       a remembered key, as the store has it (e2e_keys); WHEN - for none
    keymany N                 N remembered keys, sip:k0@example.org to sip:k(N-1)@example.org
    keysreset                no remembered keys
    appnotify AOR EVENT TYPE BODY...
                              a NOTIFY to an app's account, as t48sipmsg passes it on
    appcall AOR               a call to an app's account
    mcrx FROM | mcrx          t48mcast: a stream starts coming in from FROM, or stops
    mcpause | mcresume        t48mcast: paused for a call, or carrying on after
An app's call (t48sipmsg's sipdial) is a dial from its account, its URI and header lines written to
SOCKET.dials. An app's accounts (t48sipmsg's sipacct_add, sipacct_del, sipacct_clear) register at once, but one
whose line has auth_pass=wrong fails with 401; each line is written to SOCKET.accounts, and each
sipreq to SOCKET.requests, which answers it 202 Accepted. mcjoin, mcleave and mctalk are answered
as t48mcast does, with its events; mctalk on is refused when no group is joined.
The command e2e_confirm CALL-ID is answered as t48e2e does: verified,confirmed. So are
e2e_keys, e2e_identity and e2e_forget, from what identity, key and keysreset have set."""
import json
import os
import select
import socket
import sys
import time

path, aors = sys.argv[1], sys.argv[2:]
cmd = path + ".cmd"
if os.path.exists(path):
    os.unlink(path)
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(path)
srv.listen(1)
calls = {}      # id -> the event fields of that call
answer_at = {}  # id -> when a dialled call is answered
refuse = None   # the reason the next dialled call is refused with
tls = {}        # tlsgroup and tlspq of registrations and calls, once "tls" has said
pqrefused = None
e2erefuse = None
serial = 0
keys = []       # [contact, fingerprint's first 16 hex digits, when or "-"], oldest first
identity = ""   # this phone's identity fingerprint, or none yet
apps = {}       # an app's account: AOR -> the app's id
group = None    # t48mcast's group, when joined


def send(c, **kw):
    j = json.dumps(kw)
    c.sendall(f"{len(j)}:{j},".encode())


def new_call(direction, number, name=""):
    global serial
    serial += 1
    call = dict(event=True, id=f"call-{serial}", direction=direction, accountaor=aors[0] if aors else "",
                peeruri=f"sip:{number}@pbx.example.org", param="", **tls)
    if name:
        call["peerdisplayname"] = name
    calls[call["id"]] = call
    return call


while True:
    c, _ = srv.accept()
    for aor in aors:
        send(c, event=True, type="REGISTER_OK", accountaor=aor, param="200 OK", **tls)
    buf = b""
    try:
        while True:
            now = time.time()
            for cid in [k for k, t in answer_at.items() if t <= now]:
                del answer_at[cid]
                if cid in calls:
                    send(c, type="CALL_ESTABLISHED", **calls[cid])
            text = open(cmd).read() if os.path.exists(cmd) else ""
            if text.endswith("\n"):   # a file with no line end yet is still being written
                os.unlink(cmd)
                words = text.split()
                if words and words[0] == "incoming":
                    send(c, type="CALL_INCOMING", **new_call("incoming", words[1], " ".join(words[2:])))
                elif words and words[0] == "refuse":
                    refuse = " ".join(words[1:])
                elif words and words[0] == "register":
                    aors.append(words[1])
                    send(c, event=True, type="REGISTER_OK", accountaor=words[1], param="200 OK")
                elif words and words[0] == "tls":
                    # how the server proved who it is: ML-DSA-65 unless named; tlspq when every
                    # key named is ML-DSA, standing in for libre's own decision
                    auth = " ".join(words[2:]) or "ML-DSA-65"
                    algs = [w for w in auth.split() if w not in ("under", "and")]
                    tls = dict(tlsgroup=words[1], tlsauth=auth,
                               tlspq="MLKEM" in words[1].upper() and all(a.startswith("ML-DSA-") for a in algs))
                    pqrefused = None
                    for aor in aors:
                        send(c, event=True, type="REGISTER_OK", accountaor=aor, param="200 OK", **tls)
                elif words and words[0] == "pqrefused":
                    pqrefused = " ".join(words[1:])
                    send(c, event=True, type="MODULE", accountaor=aors[0], param=f"t48pq,refused,{pqrefused}")
                    send(c, event=True, type="REGISTER_FAIL", accountaor=aors[0], param="Key was rejected by service [129]")
                elif words and words[0] == "secure":
                    for call in calls.values():
                        call["secure"] = True
                        send(c, type="CALL_MENC", **dict(call, param="0,audio,AES_CM_128_HMAC_SHA1_80"))
                elif words and words[0] == "limited":
                    for call in calls.values():
                        send(c, type="MODULE", **dict(call, param="t48pq,limited,no Record-Route"))
                elif words and words[0] == "unsafe":
                    for call in calls.values():
                        send(c, type="MODULE", **dict(call, param="t48pq,unsafe,UDP"))
                elif words and words[0] == "e2erefuse":
                    e2erefuse = " ".join(words[1:]).replace("_", " ")
                elif words and words[0] == "identity":
                    identity = "" if len(words) < 2 or words[1] == "none" else words[1]
                elif words and words[0] == "keysreset":
                    keys.clear()
                elif words and words[0] == "keymany":
                    n = int(words[1]) if len(words) > 1 else 0
                    long = len(words) > 2 and words[2] == "long"
                    keys[:] = [[("sip:" + "x" * 234 + "%05d@example.org" % i) if long
                                else f"sip:k{i}@example.org", f"{i:016x}"[:16], "-"] for i in range(n)]
                elif words and words[0] == "key":
                    contact, fp = words[1], words[2]
                    when = words[3] if len(words) > 3 else "-"
                    keys[:] = [k for k in keys if k[0] != contact]
                    keys.append([contact, fp, when])
                elif words and words[0] == "e2e":
                    detail = " ".join(words[2:]).replace("_", " ")
                    for call in calls.values():
                        send(c, type="MODULE", **dict(call, param=f"t48e2e,{words[1]},{detail}"))
                    if words[1] == "refused":   # and t48e2e ends the call
                        for cid in list(calls):
                            send(c, type="CALL_CLOSED", **dict(calls.pop(cid), param="mediaenc failed"))
                elif words and words[0] == "appnotify":
                    aor, ev, ctype = words[1:4]
                    body = text.rstrip("\n").split(" ", 4)[4]
                    send(c, event=True, type="MODULE", accountaor=aor, app=apps.get(aor, "?"),
                         param=f"t48sipmsg,notify,{aor},{ev},{ctype},{body}")
                elif words and words[0] == "appcall":
                    call = new_call("incoming", "2001")
                    call.update(accountaor=words[1], app=apps.get(words[1], "?"))
                    send(c, type="CALL_INCOMING", **call)
                elif words and words[0] == "mcrx":
                    detail = f"start,1234abcd,{words[1]}" if len(words) > 1 else "stop"
                    send(c, event=True, type="MODULE", param=f"t48mcast,rx,{detail}")
                elif words and words[0] in ("mcpause", "mcresume"):
                    send(c, event=True, type="MODULE", param=f"t48mcast,{words[0][2:]}d,")
                elif words and words[0] == "transfer":
                    old = list(calls)
                    call = new_call("outgoing", words[1])
                    for k in ("tlsgroup", "tlsauth", "tlspq"):
                        call.pop(k, None)
                    call["secure"] = False
                    send(c, type="CALL_ESTABLISHED", **call)
                    for cid in old:
                        send(c, type="CALL_CLOSED", **dict(calls.pop(cid), param="Call transferred"))
            if not select.select([c], [], [], 0.05)[0]:
                continue
            d = c.recv(4096)
            if not d:
                break
            buf += d
            while b":" in buf:
                n, rest = buf.split(b":", 1)
                if len(rest) < int(n) + 1:
                    break
                msg, buf = json.loads(rest[:int(n)]), rest[int(n) + 1:]
                what, arg = msg.get("command"), msg.get("params") or ""
                if what == "sipdial":
                    # an app's call (t48sipmsg): as a dial from its account; its headers to SOCKET.dials
                    head, _, hdrs = arg.partition("\n")
                    aor, arg = head.split(" ", 1)
                    with open(path + ".dials", "a") as f:
                        f.write(arg + "\n" + hdrs + "----\n")
                    if aor not in apps:
                        send(c, response=True, ok=False, token=msg.get("token", ""), data=f"no app account {aor}")
                        continue
                    what, msg["account"] = "dial", aor
                if what == "dial" and e2erefuse is not None:
                    send(c, event=True, type="MODULE", accountaor=aors[0], param=f"t48e2e,refused,{e2erefuse}")
                    send(c, response=True, ok=False, token=msg.get("token", ""), data="Permission denied")
                    e2erefuse = None
                    continue
                if what in ("sipacct_add", "sipacct_del", "sipacct_clear", "sipreq"):
                    ok, data, after = True, "", []
                    if what == "sipacct_add":
                        app, line = arg.split(" ", 1)
                        aor = "sip:" + line[line.index("<sip:") + 5:].split(";")[0].split(">")[0]
                        with open(path + ".accounts", "a") as f:
                            f.write(arg + "\n")
                        if aor in apps or aor in aors:
                            ok, data = False, f"already an account: {aor}"
                        else:
                            apps[aor] = app
                            data = aor
                            # as t48sipmsg: REGISTERING comes before the answer, the rest after
                            send(c, event=True, type="REGISTERING", accountaor=aor, app=app, param="")
                            after.append(dict(event=True, type="REGISTER_FAIL", accountaor=aor, app=app,
                                              param="401 Unauthorized") if "auth_pass=wrong" in line else
                                         dict(event=True, type="REGISTER_OK", accountaor=aor, app=app, param="200 OK"))
                    elif what == "sipacct_del":
                        if apps.pop(arg, None) is None:
                            ok, data = False, f"no app account {arg}"
                    elif what == "sipacct_clear":
                        for aor in [a for a, i in apps.items() if not arg or i == arg]:
                            del apps[aor]
                    else:
                        head, rest = arg.split("\n", 1)
                        tok, aor, method, uri = head.split(" ")
                        if aor not in apps:
                            ok, data = False, f"no app account {aor}"
                        else:
                            with open(path + ".requests", "a") as f:
                                f.write(arg + "\n----\n")
                            after.append(dict(event=True, type="MODULE",
                                              param=f"t48sipmsg,response,{tok},202,Accepted"))
                    send(c, response=True, ok=ok, token=msg.get("token", ""), data=data)
                    for e in after:
                        send(c, **e)
                    print(f"fakesip: {what} {arg.split(';')[0] if what == 'sipacct_add' else arg.split(chr(10))[0]}",
                          file=sys.stderr, flush=True)
                    continue
                if what in ("mcjoin", "mcleave", "mctalk"):
                    ok, data, after = True, "", []
                    if what == "mcjoin":
                        if group:
                            after.append(f"left,{group}")
                        group = arg.split(" ")[0]
                        after.append(f"joined,{group}")
                    elif what == "mcleave":
                        if group:
                            after.append(f"left,{group}")
                        group = None
                    elif arg == "on" and not group:
                        ok, data = False, "not listening to a group"
                    else:
                        after.append(f"talk,{arg}")
                    send(c, response=True, ok=ok, token=msg.get("token", ""), data=data)
                    for e in after:
                        send(c, event=True, type="MODULE", param=f"t48mcast,{e}")
                    print(f"fakesip: {what} {arg}", file=sys.stderr, flush=True)
                    continue
                if what in ("e2e_keys", "e2e_identity", "e2e_forget"):
                    ok, data = True, ""
                    if what == "e2e_keys":
                        off, lim = 0, 100
                        if arg:
                            parts = arg.split()
                            off = int(parts[0])
                            lim = int(parts[1]) if len(parts) > 1 else 100
                        lim = max(1, min(lim, 100))
                        page = list(reversed(keys))[off:off + lim]
                        data = f"total={len(keys)};" + ";".join(f"{k[0]} {k[1]} {k[2]}" for k in page)
                    elif what == "e2e_identity":
                        data = f"made {identity}" if identity else "none"
                    elif arg == "all":
                        keys.clear()
                        data = "forgotten"
                    else:
                        found = [k for k in keys if k[0] == arg]
                        if found:
                            keys[:] = [k for k in keys if k[0] != arg]
                            data = "forgotten"
                        else:
                            ok, data = False, "no such key"
                    send(c, response=True, ok=ok, token=msg.get("token", ""), data=data)
                    print(f"fakesip: {what} {arg}", file=sys.stderr, flush=True)
                    continue
                send(c, response=True, ok=True, token=msg.get("token", ""), data="")
                print(f"fakesip: {what} {arg}", file=sys.stderr, flush=True)
                if what == "dial" and pqrefused is not None:
                    # as t48pq: the connection to the server is refused before the INVITE goes
                    call = new_call("outgoing", arg)
                    calls.pop(call["id"])
                    send(c, type="CALL_OUTGOING", **call)
                    send(c, event=True, type="MODULE", accountaor=aors[0], param=f"t48pq,refused,{pqrefused}")
                    send(c, type="CALL_CLOSED", **dict(call, param="Key was rejected by service [129]"))
                elif what == "dial" and refuse is not None:
                    call = new_call("outgoing", arg)
                    calls.pop(call["id"])
                    if msg.get("account") in apps:
                        call.update(accountaor=msg["account"], app=apps[msg["account"]])
                    send(c, type="CALL_OUTGOING", **call)
                    send(c, type="CALL_CLOSED", **dict(call, param=refuse))
                    refuse = None
                elif what == "dial" and msg.get("account") in apps:
                    # from an app's account: its events say whose
                    call = new_call("outgoing", arg)
                    call.update(accountaor=msg["account"], app=apps[msg["account"]])
                    send(c, type="CALL_OUTGOING", **call)
                    send(c, type="CALL_RINGING", **call)
                    answer_at[call["id"]] = time.time() + 1.5
                elif what == "dial":
                    call = new_call("outgoing", arg)
                    send(c, type="CALL_RINGING", **call)
                    answer_at[call["id"]] = time.time() + 1.5
                elif what == "e2e_confirm" and arg in calls:
                    send(c, type="MODULE", **dict(calls[arg], param="t48e2e,verified,confirmed"))
                elif what == "accept" and arg in calls:
                    send(c, type="CALL_ESTABLISHED", **calls[arg])
                elif what == "hangup":
                    # "CALL-ID scode=486": that call; none named, every one
                    cid0 = arg.split(" ")[0]
                    for cid in ([cid0] if cid0 in calls else [] if cid0 else list(calls)):
                        send(c, type="CALL_CLOSED", **calls.pop(cid))
                        answer_at.pop(cid, None)
    except OSError:
        pass
    c.close()
    calls.clear()
    answer_at.clear()
