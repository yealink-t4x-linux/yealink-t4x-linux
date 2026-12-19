// SPDX-License-Identifier: AGPL-3.0-or-later
/* t48-tls: a TLS client for apps, so that no app has to carry TLS itself
 * (docs/tls.md). An app starts it with where to connect and how to trust
 * the far end, and gets a plain socket: what it writes there goes out
 * encrypted, what comes back arrives decrypted. The firmware ships it once,
 * built with the image's mbedTLS, and a firmware update updates TLS for
 * every app. The contract is this command line and the status line, not a
 * library, so apps stay static and independent of the image.
 *
 *   t48-tls [options] HOST PORT
 *
 * The plain side is fd 0 and 1 (standard input and output), or --sock N, a
 * stream socket used both ways. --status N gets one line once the handshake
 * is done or has failed, then is closed:
 *
 *   ok VERSION CIPHER ALPN FINGERPRINT     ALPN "-" for none; FINGERPRINT: SHA-256 of the server's certificate
 *   error KIND WORDS                        KIND: usage, resolve, connect, handshake, verify, pin, config
 *
 * When the app has nothing more to send (end of file on the plain side) the
 * server is told (close_notify) and what it still sends is passed on until it
 * closes: a request, then its whole answer. When the server closes, the plain
 * side is closed. Exit status: 0 after a clean close by either side, 2 a
 * usage error, 3 a failure before the connection was up, 4 one after. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/md.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/version.h>
#include <mbedtls/x509_crt.h>
#if defined(MBEDTLS_PSA_CRYPTO_C)
#include <psa/crypto.h>
#endif

#define DEFAULT_CA "/etc/ssl/certs/ca-certificates.crt"
#define MAX_ALPN 8
#define DRAIN_S 30          /* after the app's end of file: how long the server may take to finish and close */

static const char *usage_text =
    "t48-tls [options] HOST PORT   a TLS connection to HOST:PORT, plain on fd 0 and 1 (docs/tls.md)\n"
    "  --sock N          the plain side is stream socket N, both ways, instead of fd 0 and 1\n"
    "  --fd N            N is a TCP connection the caller already made to the server: use it (HOST names it)\n"
    "  --status N        write the outcome to fd N as one line: ok ... or error KIND WORDS\n"
    "  --ca FILE         trust the CAs in this PEM file (" DEFAULT_CA ")\n"
    "  --pin SHA256      trust only a certificate with this SHA-256 fingerprint (64 hex digits, colons allowed),\n"
    "                    whoever signed it: a camera's own self-signed one\n"
    "  --insecure        check nothing about the server (encrypted, but to whoever answers)\n"
    "  --sni NAME        the name sent and checked (HOST); --no-sni sends none and checks no name\n"
    "  --alpn LIST       protocols to offer, comma separated (h2,http/1.1)\n"
    "  --tls13           TLS 1.3 only; --tls12, TLS 1.2 only (otherwise either, and 1.2 alone again for a\n"
    "                    server that fails a hello offering both, as some cameras do)\n"
    "  --cert FILE --key FILE   a client certificate and its key (PEM)\n"
    "  --timeout S       for connecting and the handshake (10)\n";

static int status_fd = -1;

static void status(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    if (status_fd >= 0) {
        if (write(status_fd, b, (size_t)n) < 0) {}
        close(status_fd);
        status_fd = -1;
    } else {
        fprintf(stderr, "t48-tls: %.*s", n, b);
    }
}

static int fail(int code, const char *kind, const char *fmt, ...)
{
    char words[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(words, sizeof words, fmt, ap);
    va_end(ap);
    for (char *p = words; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    status("error %s %s", kind, words);
    return code;
}

static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* "ab:cd..." or "abcd...": 32 bytes, or -1 */
static int parse_pin(const char *s, unsigned char out[32])
{
    int n = 0;
    for (const char *p = s; *p;) {
        if (*p == ':') { p++; continue; }
        int hi = hexval(p[0]), lo = p[1] ? hexval(p[1]) : -1;
        if (hi < 0 || lo < 0 || n >= 32) return -1;
        out[n++] = (unsigned char)(hi * 16 + lo);
        p += 2;
    }
    return n == 32 ? 0 : -1;
}

static void hex(const unsigned char *b, int n, char *out)
{
    for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", b[i]);
}

/* connect within the time left, to any of the host's addresses */
static int dial(const char *host, const char *port, int timeout_s, char *err, size_t errn)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int r = getaddrinfo(host, port, &hints, &res);
    if (r || !res) { snprintf(err, errn, "resolve %s not found", host); return -1; }
    int fd = -1;
    for (struct addrinfo *a = res; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) continue;
        r = connect(fd, a->ai_addr, a->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {
            struct pollfd pf = {fd, POLLOUT, 0};
            int so = 0;
            socklen_t sl = sizeof so;
            if (poll(&pf, 1, timeout_s * 1000) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &sl) == 0 && !so) r = 0;
            else errno = so ? so : ETIMEDOUT;
        }
        if (r < 0) { snprintf(err, errn, "connect %s:%s: %s", host, port, strerror(errno)); close(fd); fd = -1; }
    }
    freeaddrinfo(res);
    if (fd >= 0) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    return fd;
}

static int bio_send(void *ctx, const unsigned char *b, size_t n)
{
    ssize_t r = send(*(int *)ctx, b, n, MSG_NOSIGNAL);
    if (r >= 0) return (int)r;
    return errno == EAGAIN || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
}

static int bio_recv(void *ctx, unsigned char *b, size_t n)
{
    ssize_t r = recv(*(int *)ctx, b, n, 0);
    if (r >= 0) return (int)r;
    return errno == EAGAIN || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
}

static int write_all(int fd, const unsigned char *b, size_t n)
{
    while (n) {
        ssize_t r = send(fd, b, n, MSG_NOSIGNAL);
        if (r < 0 && errno == ENOTSOCK) r = write(fd, b, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        b += r;
        n -= (size_t)r;
    }
    return 0;
}

static const char *alpn_list[MAX_ALPN + 1];
static char alpn_buf[256];

int main(int argc, char **argv)
{
    const char *ca = DEFAULT_CA, *pin = NULL, *sni = NULL, *alpn = NULL, *cert = NULL, *key = NULL, *host = NULL, *port = NULL;
    int insecure = 0, no_sni = 0, tls13 = 0, tls12 = 0, timeout_s = 10, in_fd = 0, out_fd = 1, given_fd = -1;
    unsigned char pin_bin[32];

    signal(SIGPIPE, SIG_IGN);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--insecure")) insecure = 1;
        else if (!strcmp(a, "--no-sni")) no_sni = 1;
        else if (!strcmp(a, "--tls13")) tls13 = 1;
        else if (!strcmp(a, "--tls12")) tls12 = 1;
        else if (!strcmp(a, "--help")) { fputs(usage_text, stdout); return 0; }
        else if (a[0] == '-' && a[1] == '-') {
            if (!v) return fail(2, "usage", "%s needs a value", a);
            i++;
            if (!strcmp(a, "--sock")) in_fd = out_fd = atoi(v);
            else if (!strcmp(a, "--fd")) given_fd = atoi(v);
            else if (!strcmp(a, "--status")) status_fd = atoi(v);
            else if (!strcmp(a, "--ca")) ca = v;
            else if (!strcmp(a, "--pin")) pin = v;
            else if (!strcmp(a, "--sni")) sni = v;
            else if (!strcmp(a, "--alpn")) alpn = v;
            else if (!strcmp(a, "--cert")) cert = v;
            else if (!strcmp(a, "--key")) key = v;
            else if (!strcmp(a, "--timeout")) timeout_s = atoi(v) > 0 ? atoi(v) : 10;
            else return fail(2, "usage", "unknown option %s", a);
        } else if (!host) host = a;
        else if (!port) port = a;
        else return fail(2, "usage", "too many words: %s", a);
    }
    if (!host || (!port && given_fd < 0)) { fputs(usage_text, stderr); return fail(2, "usage", "needs HOST and PORT"); }
    if (pin && parse_pin(pin, pin_bin) < 0) return fail(2, "usage", "--pin needs a SHA-256 fingerprint: 64 hex digits");
    if (!!cert != !!key) return fail(2, "usage", "--cert and --key go together");
    if (!sni) sni = host;

#if defined(MBEDTLS_PSA_CRYPTO_C)
    psa_crypto_init();
#endif
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt cas, own;
    mbedtls_pk_context own_key;
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&cas);
    mbedtls_x509_crt_init(&own);
    mbedtls_pk_init(&own_key);
    char eb[160];
    int r;

    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)"t48-tls", 7) ||
        mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT))
        return fail(3, "config", "TLS would not start");
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    if (tls12 && tls13) return fail(2, "usage", "--tls12 and --tls13 are each the only one");
    mbedtls_ssl_conf_min_tls_version(&conf, tls13 ? MBEDTLS_SSL_VERSION_TLS1_3 : MBEDTLS_SSL_VERSION_TLS1_2);
    if (tls12) mbedtls_ssl_conf_max_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
    /* how the far end is trusted: a pin or nothing is checked after the handshake, else the CA list */
    if (pin || insecure) {
        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
    } else {
        if ((r = mbedtls_x509_crt_parse_file(&cas, ca)) < 0) {
            mbedtls_strerror(r, eb, sizeof eb);
            return fail(3, "config", "the CA list %s: %s", ca, eb);
        }
        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&conf, &cas, NULL);
    }
    if (cert) {
        if ((r = mbedtls_x509_crt_parse_file(&own, cert)) < 0 ||
            (r = mbedtls_pk_parse_keyfile(&own_key, key, NULL, mbedtls_ctr_drbg_random, &drbg)) < 0 ||
            (r = mbedtls_ssl_conf_own_cert(&conf, &own, &own_key)) < 0) {
            mbedtls_strerror(r, eb, sizeof eb);
            return fail(3, "config", "the client certificate: %s", eb);
        }
    }
    if (alpn) {
        snprintf(alpn_buf, sizeof alpn_buf, "%s", alpn);
        int n = 0;
        for (char *t = strtok(alpn_buf, ","); t && n < MAX_ALPN; t = strtok(NULL, ",")) alpn_list[n++] = t;
        alpn_list[n] = NULL;
        if (n && mbedtls_ssl_conf_alpn_protocols(&conf, alpn_list)) return fail(3, "config", "bad --alpn");
    }
    if (mbedtls_ssl_setup(&ssl, &conf) || mbedtls_ssl_set_hostname(&ssl, no_sni ? NULL : sni))
        return fail(3, "config", "TLS would not start");

    int fd = given_fd;
    if (fd < 0) {
        char err[300];
        if ((fd = dial(host, port, timeout_s, err, sizeof err)) < 0) {
            char *sp = strchr(err, ' ');
            *sp = 0;
            return fail(3, err, "%s", sp + 1);
        }
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);   /* a caller's (--fd) may have been left non-blocking */
    struct timeval tv = {timeout_s, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    mbedtls_ssl_set_bio(&ssl, &fd, bio_send, bio_recv, NULL);
    int retried = 0;
    while ((r = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
#if defined(MBEDTLS_SSL_PROTO_TLS1_3) && defined(MBEDTLS_SSL_PROTO_TLS1_2)
        /* Servers that speak only TLS 1.2 (Reolink cameras) answer a hello that also offers 1.3
         * by signing with RSA-PSS, which mbedTLS takes in 1.3 only. Offered 1.2 alone, they sign
         * the older way: once more, on a new connection, with 1.2 alone. */
        if (r == MBEDTLS_ERR_SSL_ILLEGAL_PARAMETER && !retried && !tls13 && !tls12 && given_fd < 0) {
            char err[300];
            retried = 1;
            close(fd);
            mbedtls_ssl_conf_max_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
            mbedtls_ssl_session_reset(&ssl);
            if ((fd = dial(host, port, timeout_s, err, sizeof err)) < 0) {
                char *sp = strchr(err, ' ');
                *sp = 0;
                return fail(3, err, "%s", sp + 1);
            }
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            continue;
        }
#endif
        uint32_t flags = mbedtls_ssl_get_verify_result(&ssl);
        if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && flags) {
            char vb[256];
            mbedtls_x509_crt_verify_info(vb, sizeof vb, "", flags);
            return fail(3, "verify", "%s's certificate: %s", host, vb);
        }
        mbedtls_strerror(r, eb, sizeof eb);
        return fail(3, "handshake", "with %s: %s", host, eb);
    }
    struct timeval none = {0, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &none, sizeof none);

    /* the server's certificate: its fingerprint, which a pin must match */
    char fp[65] = "-";
    const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&ssl);
    if (peer) {
        unsigned char h[32];
        mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), peer->raw.p, peer->raw.len, h);
        hex(h, 32, fp);
        if (pin && memcmp(h, pin_bin, 32)) return fail(3, "pin", "%s's certificate is %s, not the one pinned", host, fp);
    } else if (pin) {
        return fail(3, "pin", "%s showed no certificate", host);
    }
    const char *proto = mbedtls_ssl_get_alpn_protocol(&ssl);
    status("ok %s %s %s %s", mbedtls_ssl_get_version(&ssl), mbedtls_ssl_get_ciphersuite(&ssl), proto ? proto : "-", fp);

    /* the relay: plain in, encrypted out, and back */
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    unsigned char b[16384];
    int code = 0, sent_all = 0;
    for (;;) {
        /* what mbedTLS already holds decrypted is passed on before waiting */
        while (mbedtls_ssl_get_bytes_avail(&ssl)) {
            r = mbedtls_ssl_read(&ssl, b, sizeof b);
            if (r <= 0) break;
            if (write_all(out_fd, b, (size_t)r) < 0) goto plain_gone;
        }
        struct pollfd pf[2] = {{sent_all ? -1 : in_fd, POLLIN, 0}, {fd, POLLIN, 0}};
        int pr = poll(pf, 2, sent_all ? DRAIN_S * 1000 : -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            code = 4;
            break;
        }
        if (pr == 0) break;   /* the app is done, and the server said nothing more for DRAIN_S */
        if (pf[1].revents) {
            r = mbedtls_ssl_read(&ssl, b, sizeof b);
            if (r > 0) {
                if (write_all(out_fd, b, (size_t)r) < 0) goto plain_gone;
            } else if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
                       || r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
#endif
            ) {
                /* nothing for the app yet */
            } else {
                /* the server closed (0 or close_notify) or the connection broke */
                code = r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ? 0 : 4;
                if (code) { mbedtls_strerror(r, eb, sizeof eb); fprintf(stderr, "t48-tls: %s: %s\n", host, eb); }
                break;
            }
        }
        if (pf[0].revents) {
            ssize_t n = read(in_fd, b, sizeof b);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) {
                /* the app has said all it will: tell the server, and pass on the rest of its answer */
                mbedtls_ssl_close_notify(&ssl);
                sent_all = 1;
                continue;
            }
            for (ssize_t at = 0; at < n;) {
                r = mbedtls_ssl_write(&ssl, b + at, (size_t)(n - at));
                if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) {
                    struct pollfd w = {fd, r == MBEDTLS_ERR_SSL_WANT_WRITE ? POLLOUT : POLLIN, 0};
                    poll(&w, 1, 1000);
                    continue;
                }
                if (r <= 0) { code = 4; goto done; }
                at += r;
            }
        }
    }
    goto done;
plain_gone:
    /* the app closed its side: tell the server, and go */
    mbedtls_ssl_close_notify(&ssl);
done:
    close(fd);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_x509_crt_free(&cas);
    mbedtls_x509_crt_free(&own);
    mbedtls_pk_free(&own_key);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    return code;
}
