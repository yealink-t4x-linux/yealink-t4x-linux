#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""HTTP/1.1 and WebSocket for libt48's clients' tests, plain on PORT and over TLS on PORT+1.
    httpserver.py PORT CERT KEY
/get: hello. /post: the body back, with its Content-Type. /chunked: in chunks. /close: no length, then close.
/count: how many requests this connection has carried (keep-alive). /big: a megabyte. /redirect: 302.
/basic, /digest: logins (user, secret). /ws: a WebSocket that echoes."""
import base64, hashlib, os, socket, ssl, sys, threading

PORT, CERT, KEY = int(sys.argv[1]), sys.argv[2], sys.argv[3]
BIG = bytes((i * 7) & 255 for i in range(1 << 20))
NONCE = "a1b2c3d4"


def md5(s):
    return hashlib.md5(s.encode()).hexdigest()


def read_line(f):
    l = f.readline(65536)
    return l.decode("latin-1").rstrip("\r\n") if l else None


def reply(f, status, body=b"", headers=()):
    head = [f"HTTP/1.1 {status}"] + list(headers)
    if not any(h.lower().startswith(("content-length", "transfer-encoding")) for h in headers):
        head.append(f"Content-Length: {len(body)}")
    f.write(("\r\n".join(head) + "\r\n\r\n").encode() + body)
    f.flush()


def digest_ok(auth, method, path):
    p = {}
    for part in auth[7:].split(","):
        k, _, v = part.strip().partition("=")
        p[k] = v.strip('"')
    ha1, ha2 = md5(f"user:t48:secret"), md5(f"{method}:{path}")
    want = md5(f"{ha1}:{NONCE}:{p.get('nc')}:{p.get('cnonce')}:auth:{ha2}")
    return p.get("username") == "user" and p.get("uri") == path and p.get("response") == want


def ws_echo(sock, f):
    while True:
        h = f.read(2)
        if len(h) < 2:
            return
        op, n = h[0] & 15, h[1] & 127
        if n == 126:
            n = int.from_bytes(f.read(2), "big")
        elif n == 127:
            n = int.from_bytes(f.read(8), "big")
        mask = f.read(4) if h[1] & 128 else b"\0\0\0\0"
        data = bytes(b ^ mask[i % 4] for i, b in enumerate(f.read(n)))
        if op == 8:
            f.write(b"\x88\x02\x03\xe8"); f.flush(); return
        out = data.upper() if op == 1 else data
        hdr = bytes([0x80 | op]) + (bytes([len(out)]) if len(out) < 126 else b"\x7e" + len(out).to_bytes(2, "big"))
        f.write(hdr + out); f.flush()


def serve(sock):
    f = sock.makefile("rwb")
    count = 0
    try:
        while True:
            line = read_line(f)
            if not line:
                return
            method, path, _ = line.split(" ", 2)
            hd = {}
            while True:
                l = read_line(f)
                if not l:
                    break
                k, _, v = l.partition(":")
                hd[k.strip().lower()] = v.strip()
            body = f.read(int(hd.get("content-length", 0))) if "content-length" in hd else b""
            count += 1
            if path == "/get":
                reply(f, "200 OK", b"hello")
            elif path == "/post":
                reply(f, "200 OK", hd.get("content-type", "").encode() + b"|" + body)
            elif path == "/chunked":
                f.write(b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n7\r\n, world\r\n0\r\nX-Trailer: 1\r\n\r\n"); f.flush()
            elif path == "/close":
                f.write(b"HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nto the end"); f.flush(); return
            elif path == "/count":
                reply(f, "200 OK", str(count).encode())
            elif path == "/big":
                reply(f, "200 OK", BIG)
            elif path == "/redirect":
                reply(f, "302 Found", b"", ("Location: /get",))
            elif path == "/basic":
                if hd.get("authorization") == "Basic " + base64.b64encode(b"user:secret").decode():
                    reply(f, "200 OK", b"basic ok")
                else:
                    reply(f, "401 Unauthorized", b"", ('WWW-Authenticate: Basic realm="t48"',))
            elif path == "/digest":
                a = hd.get("authorization", "")
                if a.startswith("Digest ") and digest_ok(a, method, path):
                    reply(f, "200 OK", b"digest ok")
                else:
                    reply(f, "401 Unauthorized", b"", (f'WWW-Authenticate: Digest realm="t48", nonce="{NONCE}", qop="auth", opaque="o1"',))
            elif path == "/ws" and hd.get("upgrade", "").lower() == "websocket":
                acc = base64.b64encode(hashlib.sha1((hd["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
                f.write(f"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: {acc}\r\n\r\n".encode())
                f.flush()
                ws_echo(sock, f)
                return
            else:
                reply(f, "404 Not Found", b"no")
    except (OSError, ValueError, ssl.SSLError):
        pass
    finally:
        try:
            sock.close()
        except OSError:
            pass


def listen(port, ctx):
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("127.0.0.1", port))
    ls.listen(16)
    while True:
        c, _ = ls.accept()
        if ctx:
            try:
                c = ctx.wrap_socket(c, server_side=True)
            except (ssl.SSLError, OSError):
                c.close()
                continue
        threading.Thread(target=serve, args=(c,), daemon=True).start()


ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(CERT, KEY)
threading.Thread(target=listen, args=(PORT + 1, ctx), daemon=True).start()
listen(PORT, None)
