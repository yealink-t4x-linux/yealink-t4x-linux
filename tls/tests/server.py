#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""A TLS server for t48-tls's tests: echoes what comes, then closes when the client does.
    server.py PORT CERT KEY [--client-ca FILE] [--alpn a,b] [--max12]"""
import socket, ssl, sys, threading
port, cert, key = int(sys.argv[1]), sys.argv[2], sys.argv[3]
args = sys.argv[4:]
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(cert, key)
if "--client-ca" in args:
    ctx.load_verify_locations(args[args.index("--client-ca") + 1])
    ctx.verify_mode = ssl.CERT_REQUIRED
if "--alpn" in args:
    ctx.set_alpn_protocols(args[args.index("--alpn") + 1].split(","))
if "--max12" in args:
    ctx.maximum_version = ssl.TLSVersion.TLSv1_2


def serve(c):
    try:
        with ctx.wrap_socket(c, server_side=True) as s:
            while True:
                d = s.recv(65536)
                if not d:
                    break
                s.sendall(d)
    except (ssl.SSLError, OSError):
        pass


ls = socket.socket()
ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
ls.bind(("127.0.0.1", port))
ls.listen(8)
print("listening", port, flush=True)
while True:
    c, _ = ls.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
