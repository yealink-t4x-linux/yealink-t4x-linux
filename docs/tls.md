# TLS for apps: t48-tls

Apps are single static programs ([app-protocol.md](app-protocol.md)), so an app that needs TLS has had to carry it: mbedTLS is about 600 KB in each one that does (Radio, CCTV, UberSDR). `t48-tls` is a TLS client in the firmware that any app can run instead. It is built once, with the image's mbedTLS, and a firmware update updates TLS for every app that uses it.

The contract is a command line and a status line, not a library: an app stays a static program that depends on nothing in the image but this program being there, and works without it on older firmware if it carries its own TLS as before.

## From an app (libt48)

The shell sets `T48_TLS` to the helper's path for apps and agents (level 12; unset where there is none). `t48_tls_connect()` starts it and hands back a plain socket: what the app writes there goes to the server encrypted, and the server's answer comes back decrypted.

```c
t48_tls_opts o = {0};                       /* the phone's CA list, the host's name, TLS 1.2 or 1.3 */
t48_tls_info info;
char err[200];
int fd = t48_tls_connect("api.example.org", "443", &o, &info, err, sizeof err);
if (fd < 0) { /* err says why; info.failure is resolve, connect, handshake, verify, pin or config */ }
write(fd, request, len);                    /* as if the server spoke plain HTTP */
... read(fd, ...) until it closes ...
t48_tls_close(fd);
```

| Option | |
|---|---|
| `ca` | a PEM file of CAs to trust instead of the phone's (`/etc/ssl/certs/ca-certificates.crt`) |
| `pin` | trust only a certificate whose SHA-256 fingerprint is this (64 hex digits, colons allowed), whoever signed it: a camera's or a radio server's own self-signed certificate. The fingerprint comes back in `info.fingerprint` on every connection, so an app can keep it the first time and pin it from then on |
| `insecure` | check nothing: encrypted, but to whoever answers. For a device on the owner's own network that has a certificate no one can check |
| `sni`, `no_sni` | the name sent and checked (the host's by default), or none |
| `alpn` | protocols to offer, `h2,http/1.1`; the one chosen is in `info.alpn` |
| `tls13`, `tls12` | TLS 1.3 only, or 1.2 only. Otherwise either; and a server that fails a hello offering both with a bad field (a Reolink camera, which speaks 1.2 and signs it with RSA-PSS, as mbedTLS takes only in 1.3) is tried once more, on a new connection, with 1.2 alone |
| `cert`, `key` | a client certificate and its key, PEM files in the app's folder |
| `timeout_s` | for connecting and the handshake (10 s) |

`t48_tls_wrap(tcp, host, &o, &info, err, n)` does the same on a TCP connection the app has made itself: through a proxy, or after a protocol's own plain start (SMTP's STARTTLS, IMAP, XMPP). The helper takes the connection over (`--fd`), and the app carries on with the plain socket it is given.

`t48_tls_ok()` says whether the phone has the helper. The helper is the app's child, runs as the app's user, and ends when the app closes the socket (`t48_tls_close()` also reaps it) or when the server closes.

## HTTP

For most apps the helper is out of sight: libt48's HTTP client uses it for `https://` addresses, and its WebSocket client for `wss://`.

```c
t48_http *h = t48_http_new(NULL, 10000, 0);       /* TLS options (NULL: the phone's CA list), timeout, the largest answer */
t48_http_reply r;
if (t48_http_get(h, "https://api.example.org/v1/thing", &r, err, sizeof err) == 200) use(r.body, r.len);
t48_http_post(h, "https://api.example.org/v1/thing", "application/json", json, strlen(json), &r, err, sizeof err);
t48_http_request(h, "PUT", url, "X-Extra: 1\r\n", body, len, &r, err, sizeof err);   /* any method, more headers */
t48_http_free(h);
```

- HTTP/1.1, `http://` directly and `https://` through the helper. The connection is kept open between requests to the same server (`t48_http_close` drops it), and one the server has let go is opened again once.
- A login in the address, `https://user:password@host/`, is sent as Basic or Digest (MD5, qop auth), whichever the server asks for, and kept for the next request.
- The answer: its status, its body (`r.body`, NUL terminated, `r.len` bytes, good until the next request on the same `t48_http`) and its headers (`r.head`, `t48_http_header(h, "Location")`). A body by Content-Length, in chunks, or to the end of the connection; one bigger than the limit given (8 MB unless set) fails.
- Redirects are not followed: a 3xx and its Location are the caller's.
- `t48_http_tls_info(h)` says how the last `https://` connection went, its certificate's fingerprint among it, to pin next time.
- One request at a time on each `t48_http`; a thread each for several at once (CCTV has one per camera).

## WebSocket

`t48_ws_open("wss://host/path", ...)` is as `ws://` was: the helper makes the connection, with the phone's CA list; `t48_ws_open_tls(url, &opts, ...)` takes the same options as `t48_tls_connect` (a pin for a server with its own certificate). After the upgrade nothing differs: `t48_ws_fd`, `t48_ws_read`, `t48_ws_send_text`, `t48_ws_close`.

## The command

```
t48-tls [options] HOST PORT
```

The same options as words (`--ca FILE`, `--pin SHA256`, `--insecure`, `--sni NAME`, `--no-sni`, `--alpn LIST`, `--tls13`, `--tls12`, `--cert FILE --key FILE`, `--timeout S`), and:

- **The plain side** is standard input and output, or `--sock N`, a stream socket used both ways (what libt48 uses).
- **`--fd N`**: a TCP connection to the server the caller has already made (through a proxy, say); HOST still names the server for SNI and the check.
- **`--status N`**: one line once the handshake is done or has failed, then the descriptor is closed: `ok VERSION CIPHER ALPN FINGERPRINT` (ALPN `-` for none), or `error KIND WORDS` with KIND one of `usage`, `resolve`, `connect`, `handshake`, `verify`, `pin`, `config`. Without it the line goes to standard error.
- **Closing:** at the end of the app's input the server is told (close_notify) and what it still sends is passed on until it closes, so a request and its whole answer work through a pipe. When the server closes, the plain side is closed.
- **Exit status:** 0 after a clean close, 2 a usage error, 3 a failure before the connection was up, 4 one after.

From a shell, for example: `printf 'GET / HTTP/1.0\r\nHost: example.org\r\n\r\n' | t48-tls example.org 443`.

## Cost

One process per connection, which copies each byte once more between two sockets. For an app's rates (pictures, a stream, an API) that is small on the phone's processor; for a connection that carries a lot all the time, an app may still prefer its own TLS.

## Building and tests

`tls/`, plain make against mbedTLS 3.x: the image builds it with its own (`buildroot/package/t48-tls`), a PC with its own or with `tools/host-mbedtls.sh` (Ubuntu 24.04 has 2.28). The SDK carries a static PC build, and its simulator passes it to apps, so their tests can use it. An emulator image has one too, `bin/t48-tls`, which `t48-sim --emu` tells apps of (emulator level 2, [emu-protocol.md](emu-protocol.md)). `make -C tls check` runs it, and libt48's HTTP and WebSocket clients plain and through it (`tests/httptest.c` against `tests/httpserver.py`: GET, POST, chunks, keep-alive, to the end, a megabyte, a redirect, Basic and Digest, a wrong password, the size limit, a WebSocket echo, an untrusted certificate), against Python TLS servers with certificates made for the test: a CA's, a self-signed one by pin and with no check, a wrong name, ALPN, TLS 1.3 only against a TLS 1.2 server, a client certificate, a megabyte there and back, nothing listening, no such host, and an app's side through libt48.
