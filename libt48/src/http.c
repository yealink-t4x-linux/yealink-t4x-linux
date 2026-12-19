// SPDX-License-Identifier: AGPL-3.0-or-later
/* libt48: a small HTTP/1.1 client (docs/tls.md#http). http:// directly,
 * https:// through the firmware's TLS helper (tls.c), with the connection
 * kept open between requests to the same server. A login in the address
 * (user:password@) is sent as Basic or Digest (RFC 7617, RFC 7616 with MD5
 * and qop auth), as the server asks. A reply's body is read by its length,
 * in chunks, or to the end of the connection. Redirects are not followed:
 * the status and Location are the caller's. One request at a time per
 * connection object, from one thread. */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "t48.h"

#define HEAD_MAX 16384

struct t48_http {
    t48_tls_opts tls;
    int has_tls;
    int timeout_ms;
    size_t max_body;
    int fd, fd_tls;                 /* the open connection, and whether it is the helper's */
    char conn_key[300];             /* scheme://host:port it is to */
    char *head;                     /* the last reply's status line and headers */
    char *body;
    size_t cap;
    /* the login the server last asked for, kept for the next request */
    int auth;                       /* 0 none yet, 1 Basic, 2 Digest */
    char realm[128], nonce[160], opaque[160], qop[16];
    unsigned nc;
    t48_tls_info info;
};

/* ---------- MD5 (RFC 1321), for Digest ---------- */

static uint32_t rotl(uint32_t x, int c) { return x << c | x >> (32 - c); }

static void md5(const unsigned char *msg, size_t len, unsigned char out[16])
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af,
        0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
        0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8,
        0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 0xf4292244, 0x432aff97,
        0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
        0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const int R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
                              4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe, h3 = 0x10325476;
    size_t n = ((len + 8) / 64 + 1) * 64;
    unsigned char *m = calloc(n, 1);
    if (!m) { memset(out, 0, 16); return; }
    memcpy(m, msg, len);
    m[len] = 0x80;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) m[n - 8 + i] = (unsigned char)(bits >> (8 * i));
    for (size_t off = 0; off < n; off += 64) {
        uint32_t w[16], a = h0, b = h1, c = h2, d = h3;
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)m[off + 4 * i] | (uint32_t)m[off + 4 * i + 1] << 8 | (uint32_t)m[off + 4 * i + 2] << 16 | (uint32_t)m[off + 4 * i + 3] << 24;
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16) f = (b & c) | (~b & d), g = i;
            else if (i < 32) f = (d & b) | (~d & c), g = (5 * i + 1) % 16;
            else if (i < 48) f = b ^ c ^ d, g = (3 * i + 5) % 16;
            else f = c ^ (b | ~d), g = (7 * i) % 16;
            uint32_t t = d;
            d = c, c = b;
            b = b + rotl(a + f + K[i] + w[g], R[i]);
            a = t;
        }
        h0 += a, h1 += b, h2 += c, h3 += d;
    }
    free(m);
    uint32_t h[4] = {h0, h1, h2, h3};
    for (int i = 0; i < 16; i++) out[i] = (unsigned char)(h[i / 4] >> (8 * (i % 4)));
}

static void md5_hex(const char *s, char out[33])
{
    unsigned char d[16];
    md5((const unsigned char *)s, strlen(s), d);
    for (int i = 0; i < 16; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

static void base64(const unsigned char *in, size_t n, char *out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = t[v >> 18 & 63];
        out[o++] = t[v >> 12 & 63];
        out[o++] = i + 1 < n ? t[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[o] = 0;
}

/* ---------- the address ---------- */

struct url { int tls; char host[256], port[8], path[1024], user[128], pass[128]; };

static void pct_decode(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        unsigned hi, lo;
        if (*p == '%' && p[1] && p[2] && sscanf(p + 1, "%1x%1x", &hi, &lo) == 2) { *o++ = (char)(hi * 16 + lo); p += 2; }
        else *o++ = *p;
    }
    *o = 0;
}

int t48_http_parse_url(const char *url, int *tls, char *host, size_t hn, char *port, size_t pn, char *path, size_t pathn)
{
    const char *h;
    if (!strncmp(url, "http://", 7)) *tls = 0, h = url + 7;
    else if (!strncmp(url, "https://", 8)) *tls = 1, h = url + 8;
    else return 0;
    const char *end = h + strcspn(h, "/?#");
    const char *at = NULL;
    for (const char *p = h; p < end; p++) if (*p == '@') at = p;
    if (at) h = at + 1;
    const char *colon = NULL;
    if (*h == '[') {
        const char *rb = memchr(h, ']', (size_t)(end - h));
        if (!rb) return 0;
        snprintf(host, hn, "%.*s", (int)(rb - h - 1), h + 1);
        colon = rb + 1 < end && rb[1] == ':' ? rb + 1 : NULL;
    } else {
        colon = memchr(h, ':', (size_t)(end - h));
        snprintf(host, hn, "%.*s", (int)((colon ? colon : end) - h), h);
    }
    if (!host[0]) return 0;
    if (colon) snprintf(port, pn, "%.*s", (int)(end - colon - 1), colon + 1);
    else snprintf(port, pn, "%s", *tls ? "443" : "80");
    snprintf(path, pathn, "%s%s", *end == '/' ? "" : "/", *end == '#' ? "" : end);
    char *hash = strchr(path, '#');
    if (hash) *hash = 0;
    return atoi(port) > 0 && atoi(port) < 65536;
}

static int parse(const char *s, struct url *u)
{
    memset(u, 0, sizeof *u);
    if (!t48_http_parse_url(s, &u->tls, u->host, sizeof u->host, u->port, sizeof u->port, u->path, sizeof u->path)) return 0;
    const char *h = s + (u->tls ? 8 : 7), *end = h + strcspn(h, "/?#"), *at = NULL;
    for (const char *p = h; p < end; p++) if (*p == '@') at = p;
    if (at) {
        const char *c = memchr(h, ':', (size_t)(at - h));
        snprintf(u->user, sizeof u->user, "%.*s", (int)((c ? c : at) - h), h);
        if (c) snprintf(u->pass, sizeof u->pass, "%.*s", (int)(at - c - 1), c + 1);
        pct_decode(u->user);
        pct_decode(u->pass);
    }
    return 1;
}

/* ---------- the connection ---------- */

t48_http *t48_http_new(const t48_tls_opts *tls, int timeout_ms, size_t max_body)
{
    t48_http *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    if (tls) { h->tls = *tls; h->has_tls = 1; }
    h->timeout_ms = timeout_ms > 0 ? timeout_ms : 10000;
    h->max_body = max_body ? max_body : 8 * 1024 * 1024;
    h->fd = -1;
    h->head = malloc(HEAD_MAX + 1);
    if (!h->head) { free(h); return NULL; }
    h->head[0] = 0;
    return h;
}

void t48_http_close(t48_http *h)
{
    if (!h || h->fd < 0) return;
    if (h->fd_tls) t48_tls_close(h->fd);
    else close(h->fd);
    h->fd = -1;
    h->conn_key[0] = 0;
}

void t48_http_free(t48_http *h)
{
    if (!h) return;
    t48_http_close(h);
    free(h->head);
    free(h->body);
    free(h);
}

const t48_tls_info *t48_http_tls_info(const t48_http *h) { return h ? &h->info : NULL; }

static int dial(const struct url *u, int timeout_ms, char *err, size_t errn)
{
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(u->host, u->port, &hints, &res) || !res) { snprintf(err, errn, "%s not found", u->host); return -1; }
    int fd = -1;
    for (struct addrinfo *a = res; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) continue;
        int r = connect(fd, a->ai_addr, a->ai_addrlen), e = 0;
        if (r < 0 && errno == EINPROGRESS) {
            struct pollfd pf = {fd, POLLOUT, 0};
            socklen_t el = sizeof e;
            if (poll(&pf, 1, timeout_ms) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) == 0 && !e) r = 0;
            else errno = e ? e : ETIMEDOUT;
        }
        if (r < 0) { snprintf(err, errn, "Cannot reach %s: %s", u->host, strerror(errno)); close(fd); fd = -1; }
    }
    freeaddrinfo(res);
    return fd;
}

static int open_conn(t48_http *h, const struct url *u, char *err, size_t errn)
{
    char key[sizeof h->conn_key];
    snprintf(key, sizeof key, "%s://%s:%s", u->tls ? "https" : "http", u->host, u->port);
    if (h->fd >= 0 && !strcmp(key, h->conn_key)) return 0;
    t48_http_close(h);
    if (u->tls) {
        t48_tls_opts o = h->has_tls ? h->tls : (t48_tls_opts){0};
        if (!o.timeout_s) o.timeout_s = (h->timeout_ms + 999) / 1000;
        h->fd = t48_tls_connect(u->host, u->port, &o, &h->info, err, errn);
        h->fd_tls = 1;
    } else {
        h->fd = dial(u, h->timeout_ms, err, errn);
        h->fd_tls = 0;
    }
    if (h->fd < 0) return -1;
    fcntl(h->fd, F_SETFL, fcntl(h->fd, F_GETFL) | O_NONBLOCK);
    snprintf(h->conn_key, sizeof h->conn_key, "%s", key);
    return 0;
}

static int send_all(int fd, const void *p, size_t n, long long deadline)
{
    const char *b = p;
    while (n) {
        ssize_t k = send(fd, b, n, MSG_NOSIGNAL);
        if (k < 0 && (errno == EAGAIN || errno == EINTR)) {
            struct pollfd pf = {fd, POLLOUT, 0};
            int left = (int)(deadline - t48_now_ms());
            if (left <= 0 || poll(&pf, 1, left) <= 0) return -1;
            continue;
        }
        if (k <= 0) return -1;
        b += k;
        n -= (size_t)k;
    }
    return 0;
}

/* bytes read and not yet used: what came after the headers, or after a chunk */
struct rd { int fd; long long deadline; char buf[16384]; size_t at, n; int eof; };

static int fill(struct rd *r)
{
    if (r->at < r->n) return 1;
    if (r->eof) return 0;
    for (;;) {
        ssize_t k = recv(r->fd, r->buf, sizeof r->buf, 0);
        if (k > 0) { r->at = 0; r->n = (size_t)k; return 1; }
        if (k == 0) { r->eof = 1; return 0; }
        if (errno != EAGAIN && errno != EINTR) return -1;
        struct pollfd pf = {r->fd, POLLIN, 0};
        int left = (int)(r->deadline - t48_now_ms());
        if (left <= 0 || poll(&pf, 1, left) <= 0) return -2;
    }
}

/* one line, CRLF taken off; -1 if the connection ended first */
static int line(struct rd *r, char *out, size_t n)
{
    size_t o = 0;
    for (;;) {
        int f = fill(r);
        if (f <= 0) return f == -2 ? -2 : -1;
        char c = r->buf[r->at++];
        if (c == '\n') { if (o && out[o - 1] == '\r') o--; out[o] = 0; return (int)o; }
        if (o + 1 < n) out[o++] = c;
    }
}

static int body_add(t48_http *h, size_t *len, const char *p, size_t n)
{
    if (*len + n > h->max_body) return -1;
    if (*len + n + 1 > h->cap) {
        size_t c = h->cap ? h->cap : 16384;
        while (c < *len + n + 1) c *= 2;
        char *b = realloc(h->body, c);
        if (!b) return -1;
        h->body = b;
        h->cap = c;
    }
    memcpy(h->body + *len, p, n);
    *len += n;
    h->body[*len] = 0;
    return 0;
}

static int body_bytes(t48_http *h, struct rd *r, size_t *len, unsigned long long want, int to_end)
{
    while (to_end || want) {
        int f = fill(r);
        if (f == 0 && to_end) return 0;
        if (f <= 0) return f == -2 ? -2 : -1;
        size_t n = r->n - r->at;
        if (!to_end && n > want) n = (size_t)want;
        if (body_add(h, len, r->buf + r->at, n) < 0) return -3;
        r->at += n;
        if (!to_end) want -= n;
    }
    return 0;
}

/* a header's value in the last reply, or NULL; good until the next request */
const char *t48_http_header(t48_http *h, const char *name)
{
    static char v[1024];
    size_t nl = strlen(name);
    for (const char *p = strchr(h->head, '\n'); p; p = strchr(p, '\n')) {
        p++;
        if (!strncasecmp(p, name, nl) && p[nl] == ':') {
            const char *s = p + nl + 1;
            while (*s == ' ' || *s == '\t') s++;
            size_t l = strcspn(s, "\r\n");
            snprintf(v, sizeof v, "%.*s", (int)l, s);
            return v;
        }
    }
    return NULL;
}

/* a parameter of a WWW-Authenticate header: key="value" or key=value */
static void auth_param(const char *h, const char *key, char *out, size_t n)
{
    size_t kl = strlen(key);
    out[0] = 0;
    for (const char *p = h; (p = strcasestr(p, key)); p += kl) {
        if (p > h && p[-1] != ' ' && p[-1] != ',') continue;
        const char *v = p + kl;
        while (*v == ' ') v++;
        if (*v != '=') continue;
        v++;
        while (*v == ' ') v++;
        if (*v == '"') { v++; snprintf(out, n, "%.*s", (int)strcspn(v, "\""), v); }
        else snprintf(out, n, "%.*s", (int)strcspn(v, ", "), v);
        return;
    }
}

static void authorization(t48_http *h, const struct url *u, const char *method, char *out, size_t n)
{
    out[0] = 0;
    if (!u->user[0] || !h->auth) return;
    if (h->auth == 1) {
        char up[260], b[360];
        snprintf(up, sizeof up, "%s:%s", u->user, u->pass);
        base64((const unsigned char *)up, strlen(up), b);
        snprintf(out, n, "Authorization: Basic %s\r\n", b);
        return;
    }
    char a1[512], a2[1200], ha1[33], ha2[33], resp[33], cnonce[17], all[600];
    snprintf(a1, sizeof a1, "%s:%s:%s", u->user, h->realm, u->pass);
    snprintf(a2, sizeof a2, "%s:%s", method, u->path);
    md5_hex(a1, ha1);
    md5_hex(a2, ha2);
    snprintf(cnonce, sizeof cnonce, "%08x%08x", (unsigned)rand(), (unsigned)time(NULL));
    h->nc++;
    if (h->qop[0]) snprintf(all, sizeof all, "%s:%s:%08x:%s:auth:%s", ha1, h->nonce, h->nc, cnonce, ha2);
    else snprintf(all, sizeof all, "%s:%s:%s", ha1, h->nonce, ha2);
    md5_hex(all, resp);
    int k = snprintf(out, n, "Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\", algorithm=MD5",
                     u->user, h->realm, h->nonce, u->path, resp);
    if (h->qop[0] && k > 0 && (size_t)k < n) k += snprintf(out + k, n - (size_t)k, ", qop=auth, nc=%08x, cnonce=\"%s\"", h->nc, cnonce);
    if (h->opaque[0] && k > 0 && (size_t)k < n) k += snprintf(out + k, n - (size_t)k, ", opaque=\"%s\"", h->opaque);
    if (k > 0 && (size_t)k < n) snprintf(out + k, n - (size_t)k, "\r\n");
}

/* one exchange on the open connection: the status, or -1 (the connection is unusable) / -2 (too big) */
static int exchange(t48_http *h, const struct url *u, const char *method, const char *headers, const void *body, size_t len,
                    int *keep, size_t *blen, char *err, size_t errn)
{
    long long deadline = t48_now_ms() + h->timeout_ms;
    char auth[1400], *req;
    authorization(h, u, method, auth, sizeof auth);
    int has_body = body || !strcmp(method, "POST") || !strcmp(method, "PUT");
    size_t rl = strlen(u->path) + strlen(u->host) + (headers ? strlen(headers) : 0) + strlen(auth) + 300;
    if (!(req = malloc(rl))) { snprintf(err, errn, "Out of memory"); return -1; }
    int n = snprintf(req, rl, "%s %s HTTP/1.1\r\nHost: %s%s%s\r\nUser-Agent: t48\r\nConnection: keep-alive\r\n%s%s",
                     method, u->path, u->host, strcmp(u->port, u->tls ? "443" : "80") ? ":" : "",
                     strcmp(u->port, u->tls ? "443" : "80") ? u->port : "", auth, headers ? headers : "");
    if (has_body) n += snprintf(req + n, rl - (size_t)n, "Content-Length: %zu\r\n", len);
    n += snprintf(req + n, rl - (size_t)n, "\r\n");
    int bad = send_all(h->fd, req, (size_t)n, deadline) || (len && send_all(h->fd, body, len, deadline));
    free(req);
    if (bad) { snprintf(err, errn, "Cannot send to %s", u->host); return -1; }

    struct rd r;   /* on the stack: one connection object to a thread, many threads */
    memset(&r, 0, sizeof r);
    r.fd = h->fd;
    r.deadline = deadline;
    char ln[HEAD_MAX];
    int status = 0, minor = 1;
    size_t hl = 0;
    /* the status line (a 100 Continue is skipped), then the headers */
    for (;;) {
        int k = line(&r, ln, sizeof ln);
        if (k < 0) { snprintf(err, errn, k == -2 ? "%s did not answer" : "%s closed the connection", u->host); return -1; }
        if (sscanf(ln, "HTTP/1.%d %d", &minor, &status) != 2) { snprintf(err, errn, "%s: not an HTTP answer", u->host); return -1; }
        hl = (size_t)snprintf(h->head, HEAD_MAX, "%s\n", ln);
        for (;;) {
            if ((k = line(&r, ln, sizeof ln)) < 0) { snprintf(err, errn, "%s: cut short", u->host); return -1; }
            if (!k) break;
            if (hl + (size_t)k + 2 < HEAD_MAX) hl += (size_t)snprintf(h->head + hl, HEAD_MAX - hl, "%s\n", ln);
        }
        if (status != 100) break;
    }
    const char *te = t48_http_header(h, "Transfer-Encoding"), *cl, *co;
    int chunked = te && strcasestr(te, "chunked");
    cl = t48_http_header(h, "Content-Length");
    long long length = cl ? atoll(cl) : -1;
    co = t48_http_header(h, "Connection");
    *keep = !(co && !strcasecmp(co, "close")) && (minor >= 1 || (co && !strcasecmp(co, "keep-alive")));
    *blen = 0;
    if (h->body) h->body[0] = 0;
    int rc = 0;
    if (!strcmp(method, "HEAD") || status == 204 || status == 304 || status < 200) {
        rc = 0;
    } else if (chunked) {
        for (;;) {
            int k = line(&r, ln, sizeof ln);
            if (k < 0) { rc = k; break; }
            unsigned long long sz = strtoull(ln, NULL, 16);
            if (!sz) { while ((k = line(&r, ln, sizeof ln)) > 0) {} break; }   /* trailers, to the empty line */
            if ((rc = body_bytes(h, &r, blen, sz, 0)) < 0) break;
            if (line(&r, ln, sizeof ln) < 0) { rc = -1; break; }
        }
    } else if (length >= 0) {
        rc = body_bytes(h, &r, blen, (unsigned long long)length, 0);
    } else {
        rc = body_bytes(h, &r, blen, 0, 1);
        *keep = 0;
    }
    if (rc == -3) { snprintf(err, errn, "%s: the answer is too big", u->host); return -2; }
    if (rc < 0) { snprintf(err, errn, rc == -2 ? "%s stopped answering" : "%s: the answer was cut short", u->host); return -1; }
    if (r.at < r.n) *keep = 0;   /* more than was asked for: not a connection to trust again */
    if (!h->body) body_add(h, blen, "", 0);
    return status;
}

int t48_http_request(t48_http *h, const char *method, const char *url, const char *headers, const void *body, size_t len,
                     t48_http_reply *reply, char *err, size_t errn)
{
    struct url u;
    if (reply) memset(reply, 0, sizeof *reply);
    if (!h || !parse(url, &u)) { snprintf(err, errn, "Not an http:// or https:// address"); return -1; }
    for (int attempt = 0; attempt < 3; attempt++) {
        int reused = h->fd >= 0;
        if (open_conn(h, &u, err, errn) < 0) return -1;
        reused = reused && h->fd >= 0;
        int keep = 0;
        size_t blen = 0;
        int st = exchange(h, &u, method, headers, body, len, &keep, &blen, err, errn);
        if (st == -1 && reused && attempt == 0) { t48_http_close(h); continue; }   /* the server had let a kept connection go */
        if (st < 0) { t48_http_close(h); return -1; }
        if (!keep) t48_http_close(h);
        /* asked to log in: the way it asks, then once more */
        if (st == 401 && u.user[0] && attempt < 2) {
            const char *wa = t48_http_header(h, "WWW-Authenticate");
            int was = h->auth;
            char stale[8];
            if (wa && !strncasecmp(wa, "Digest", 6)) {
                auth_param(wa, "realm", h->realm, sizeof h->realm);
                auth_param(wa, "nonce", h->nonce, sizeof h->nonce);
                auth_param(wa, "opaque", h->opaque, sizeof h->opaque);
                auth_param(wa, "qop", h->qop, sizeof h->qop);
                auth_param(wa, "stale", stale, sizeof stale);
                if (h->qop[0] && !strcasestr(h->qop, "auth")) h->qop[0] = 0;
                else if (h->qop[0]) snprintf(h->qop, sizeof h->qop, "auth");
                h->auth = 2;
                h->nc = 0;
                if (was == 2 && strcasecmp(stale, "true")) goto done;   /* the same login refused: wrong */
            } else if (wa && !strncasecmp(wa, "Basic", 5)) {
                if (was == 1) goto done;
                h->auth = 1;
            } else {
                goto done;
            }
            continue;
        }
    done:
        if (reply) {
            reply->status = st;
            reply->body = h->body;
            reply->len = blen;
            reply->head = h->head;
        }
        return st;
    }
    snprintf(err, errn, "%s: no answer after trying again", u.host);
    return -1;
}

int t48_http_get(t48_http *h, const char *url, t48_http_reply *reply, char *err, size_t errn)
{
    return t48_http_request(h, "GET", url, NULL, NULL, 0, reply, err, errn);
}

int t48_http_post(t48_http *h, const char *url, const char *content_type, const void *body, size_t len, t48_http_reply *reply,
                  char *err, size_t errn)
{
    char hd[200];
    snprintf(hd, sizeof hd, "Content-Type: %s\r\n", content_type ? content_type : "application/octet-stream");
    return t48_http_request(h, "POST", url, hd, body, len, reply, err, errn);
}
