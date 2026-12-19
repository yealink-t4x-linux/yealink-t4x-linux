// SPDX-License-Identifier: AGPL-3.0-or-later
/* libt48's HTTP and WebSocket clients against tests/httpserver.py, plain and through the TLS helper
 * (make check): httptest PORT PIN, where PIN is the TLS port's certificate fingerprint. */
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "t48.h"

static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char got[256];
static void on_msg(void *ctx, int type, unsigned char *data, size_t len)
{
    (void)ctx;
    snprintf(got, sizeof got, "%d:%.*s", type, (int)len, data);
}

static void run(const char *scheme, int port, const t48_tls_opts *o)
{
    char base[64], url[160], err[200];
    t48_http_reply r;
    snprintf(base, sizeof base, "%s://127.0.0.1:%d", scheme, port);
    t48_http *h = t48_http_new(o, 5000, 0);
    snprintf(url, sizeof url, "%s/get", base);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == 200 && !strcmp(r.body, "hello"), "%s GET: %d %s", scheme, r.status, err);
    snprintf(url, sizeof url, "%s/post", base);
    CHECK(t48_http_post(h, url, "application/json", "{\"a\":1}", 7, &r, err, sizeof err) == 200 && !strcmp(r.body, "application/json|{\"a\":1}"),
          "%s POST: %s", scheme, r.body ? r.body : err);
    snprintf(url, sizeof url, "%s/chunked", base);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == 200 && !strcmp(r.body, "hello, world"), "%s chunked: %s", scheme, r.body ? r.body : err);
    snprintf(url, sizeof url, "%s/count", base);
    t48_http_get(h, url, &r, err, sizeof err);
    CHECK(r.body && atoi(r.body) == 4, "%s: one connection kept open for four requests: %s", scheme, r.body ? r.body : err);
    snprintf(url, sizeof url, "%s/close", base);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == 200 && !strcmp(r.body, "to the end"), "%s no length, to the end: %s", scheme, r.body ? r.body : err);
    snprintf(url, sizeof url, "%s/count", base);
    t48_http_get(h, url, &r, err, sizeof err);
    CHECK(r.body && atoi(r.body) == 1, "%s: a new connection after one closed: %s", scheme, r.body ? r.body : err);
    snprintf(url, sizeof url, "%s/big", base);
    int ok = t48_http_get(h, url, &r, err, sizeof err) == 200 && r.len == 1 << 20;
    for (size_t i = 0; ok && i < r.len; i++) ok = (unsigned char)r.body[i] == ((i * 7) & 255);
    CHECK(ok, "%s: a megabyte, whole: %zu %s", scheme, r.len, err);
    snprintf(url, sizeof url, "%s/redirect", base);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == 302 && t48_http_header(h, "Location") && !strcmp(t48_http_header(h, "Location"), "/get"),
          "%s: a redirect is the caller's", scheme);
    snprintf(url, sizeof url, "%s://user:secret@127.0.0.1:%d/basic", scheme, port);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == 200 && !strcmp(r.body, "basic ok"), "%s Basic: %d", scheme, r.status);
    t48_http_free(h);
    h = t48_http_new(o, 5000, 0);
    snprintf(url, sizeof url, "%s://user:secret@127.0.0.1:%d/digest", scheme, port);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == 200 && !strcmp(r.body, "digest ok"), "%s Digest: %d", scheme, r.status);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == 200, "%s Digest again, the same nonce, the next count: %d", scheme, r.status);
    snprintf(url, sizeof url, "%s://user:wrong@127.0.0.1:%d/digest", scheme, port);
    t48_http_free(h);
    h = t48_http_new(o, 5000, 0);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == 401, "%s: a wrong password ends at 401: %d", scheme, r.status);
    t48_http_free(h);
    h = t48_http_new(o, 5000, 1000);
    snprintf(url, sizeof url, "%s/big", base);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == -1 && strstr(err, "too big"), "%s: more than max_body refused: %s", scheme, err);
    t48_http_free(h);

    /* the WebSocket: a text message, upper-cased back */
    snprintf(url, sizeof url, "%s://127.0.0.1:%d/ws", !strcmp(scheme, "https") ? "wss" : "ws", port);
    t48_ws *ws = t48_ws_open_tls(url, o, 5000, 4096, err, sizeof err);
    CHECK(ws != NULL, "%s WebSocket: %s", scheme, err);
    if (ws) {
        got[0] = 0;
        t48_ws_send_text(ws, "hello socket", 12);
        for (int i = 0; i < 50 && !got[0]; i++) {
            struct pollfd pf = {t48_ws_fd(ws), POLLIN, 0};
            poll(&pf, 1, 100);
            t48_ws_read(ws, on_msg, NULL);
        }
        CHECK(!strcmp(got, "1:HELLO SOCKET"), "%s WebSocket echo: %s", scheme, got);
        t48_ws_close(ws);
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    int port = atoi(argv[1]);
    char err[200];
    t48_http_reply r;
    run("http", port, NULL);
    t48_tls_opts pinned = {0};
    pinned.pin = argv[2];
    run("https", port + 1, &pinned);
    /* the phone's CA list does not know this certificate: refused, and why */
    t48_http *h = t48_http_new(NULL, 5000, 0);
    char url[96];
    snprintf(url, sizeof url, "https://127.0.0.1:%d/get", port + 1);
    CHECK(t48_http_get(h, url, &r, err, sizeof err) == -1 && strstr(err, "certificate"), "https, not trusted: %s", err);
    t48_http_free(h);
    printf("httptest: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
