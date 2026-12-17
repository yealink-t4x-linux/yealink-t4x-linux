// SPDX-License-Identifier: AGPL-3.0-or-later
/* t48-sim's emulator screen: the screen, keys, touch, hook and lamps over a
 * Unix socket, for an emulator on a PC (docs/emu-protocol.md). Chosen with
 * t48-sim --emu SOCKET, unless --script or --shot is given; built only when
 * EMU=1 (the default on a PC, never for the phone).
 *
 * One emulator at a time; a new connection replaces the old. Messages both
 * ways are u32 length (little-endian, counting the type byte) | u8 type |
 * payload; the types are in emu_proto.h. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "emu_proto.h"
#include "shell.h"

#define FRAME_MS 16     /* at most this often a changed part goes out */
#define STATE_MS 50     /* the state is looked at this often */

static int t46;                  /* --model t46s: 480x272, no touch, soft keys, a 16-bit panel */
static uint32_t *fb;
static const char *sock_path;
static int lfd = -1, cfd = -1;
static unsigned char *out;
static size_t out_len, out_off, out_cap;
static unsigned char in[T48_EMU_MAX_IN];
static size_t in_len;
static int dx0, dy0, dx1, dy1;   /* the changed part not yet sent; empty when dx1 <= dx0 */
static long long next_frame, next_state;
static char last_state[2048];

static const struct { const char *name; int code; } keys[] = {
    {"0", '0'}, {"1", '1'}, {"2", '2'}, {"3", '3'}, {"4", '4'}, {"5", '5'}, {"6", '6'}, {"7", '7'},
    {"8", '8'}, {"9", '9'}, {"star", T48_KEY_STAR}, {"hash", T48_KEY_HASH},
    {"up", T48_KEY_UP}, {"down", T48_KEY_DOWN}, {"left", T48_KEY_LEFT}, {"right", T48_KEY_RIGHT},
    {"ok", T48_KEY_OK}, {"x", T48_KEY_BACK},
    {"voldown", SK_VOLDOWN}, {"volup", SK_VOLUP}, {"headset", SK_HEADSET}, {"mute", SK_MUTE},
    {"message", SK_MESSAGE}, {"hold", SK_HOLD}, {"redial", SK_REDIAL}, {"transfer", SK_TRANSFER},
    {"speaker", SK_SPEAKER},
    {"soft1", SK_SOFT1}, {"soft2", SK_SOFT2}, {"soft3", SK_SOFT3}, {"soft4", SK_SOFT4},
};

static int key_named(const char *name)
{
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++)
        if (!strcmp(keys[i].name, name)) return keys[i].code;
    return 0;
}

static void dirty(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (dx1 <= dx0) { dx0 = x; dy0 = y; dx1 = x + w; dy1 = y + h; return; }
    if (x < dx0) dx0 = x;
    if (y < dy0) dy0 = y;
    if (x + w > dx1) dx1 = x + w;
    if (y + h > dy1) dy1 = y + h;
}

static void drop_client(void)
{
    if (cfd >= 0) close(cfd);
    cfd = -1;
    out_len = out_off = in_len = 0;
}

static void out_flush(void)
{
    while (cfd >= 0 && out_off < out_len) {
        ssize_t k = send(cfd, out + out_off, out_len - out_off, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (k > 0) { out_off += (size_t)k; continue; }
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        logmsg("emulator: disconnected");
        drop_client();
        return;
    }
    out_len = out_off = 0;
}

/* room for n more bytes at the end of the buffer */
static unsigned char *out_room(size_t n)
{
    if (out_off && out_off == out_len) out_len = out_off = 0;
    if (out_len + n > out_cap) {
        size_t cap = out_cap ? out_cap : 65536;
        while (cap < out_len + n) cap *= 2;
        unsigned char *b = realloc(out, cap);
        if (!b) return NULL;
        out = b;
        out_cap = cap;
    }
    unsigned char *p = out + out_len;
    out_len += n;
    return p;
}

static void put_u16(unsigned char *p, unsigned v) { p[0] = v & 255; p[1] = v >> 8 & 255; }
static void put_u32(unsigned char *p, uint32_t v) { p[0] = v & 255; p[1] = v >> 8 & 255; p[2] = v >> 16 & 255; p[3] = v >> 24; }

static void send_msg(char type, const void *payload, size_t n)
{
    if (cfd < 0) return;
    unsigned char *p = out_room(5 + n);
    if (!p) return;
    put_u32(p, (uint32_t)(n + 1));
    p[4] = (unsigned char)type;
    memcpy(p + 5, payload, n);
    out_flush();
}

static void send_rect(void)
{
    int x = dx0, y = dy0, w = dx1 - dx0, h = dy1 - dy0;
    size_t n = 8 + (size_t)w * (size_t)h * 4;
    unsigned char *p = out_room(5 + n);
    if (!p) return;
    put_u32(p, (uint32_t)(n + 1));
    p[4] = T48_EMU_RECT;
    put_u16(p + 5, (unsigned)x); put_u16(p + 7, (unsigned)y); put_u16(p + 9, (unsigned)w); put_u16(p + 11, (unsigned)h);
    unsigned char *q = p + 13;
    for (int r = 0; r < h; r++) {
        const uint32_t *row = fb + (size_t)(y + r) * SW + x;
        if (t46) {
            /* the T46S's panel is 16 bits: what it can show, RGB565 widened again as be_sim.c does */
            for (int i = 0; i < w; i++) {
                uint32_t c = row[i], r5 = c >> 19 & 31, g6 = c >> 10 & 63, b5 = c >> 3 & 31;
                put_u32(q + 4 * i, (r5 << 3 | r5 >> 2) << 16 | (g6 << 2 | g6 >> 4) << 8 | (b5 << 3 | b5 >> 2));
            }
        } else {
            memcpy(q, row, (size_t)w * 4);   /* every machine we build for is little-endian */
        }
        q += (size_t)w * 4;
    }
    dx0 = dy0 = dx1 = dy1 = 0;
    out_flush();
}

static void json_str(char *b, size_t n, size_t *at, const char *key, const char *v)
{
    if (*at >= n) return;
    size_t k = (size_t)snprintf(b + *at, n - *at, "%s\"%s\":\"", *at > 1 ? "," : "", key);
    *at += k;
    for (const char *s = v ? v : ""; *s && *at + 3 < n; s++) {
        if (*s == '"' || *s == '\\') b[(*at)++] = '\\';
        if ((unsigned char)*s >= 0x20) b[(*at)++] = *s;
    }
    if (*at + 1 < n) b[(*at)++] = '"';
    b[*at < n ? *at : n - 1] = 0;
}

static void state_json(char *b, size_t n)
{
    static const char *const st[][2] = {
        {"lamp.message", "lamp_message"}, {"lamp.speaker", "lamp_speaker"}, {"lamp.headset", "lamp_headset"},
        {"lamp.mute", "lamp_mute"}, {"backlight", "backlight"}, {"backlight.level", "backlight_level"},
        {"phone", "phone"}, {"route", "route"}, {"mute", "mute"}, {"peer", "peer"}, {"name", "name"},
        {"audio.route", "audio_route"}, {"sip", "sip"}, {"audio", "audio"}, {"reg", "reg"}, {"theme", "theme"},
        {"appid", "app"},
    };
    size_t at = 1;
    b[0] = '{'; b[1] = 0;
    json_str(b, n, &at, "screen", shell_screen_name());
    json_str(b, n, &at, "hook", phone_hook_off() ? "off" : "on");
    for (unsigned i = 0; i < sizeof st / sizeof st[0]; i++) json_str(b, n, &at, st[i][1], shell_state(st[i][0]));
    if (at + 2 < n) { b[at++] = '}'; b[at] = 0; }
}

static void hello(void)
{
    char j[160];
    int k = snprintf(j, sizeof j, "{\"w\":%d,\"h\":%d,\"touch\":%d,\"softkeys\":%d,\"model\":\"%s\",\"emu\":%d}",
                     SW, SH, L.touch, L.softkeys, t46 ? "t46s" : "t48s", T48_EMU_LEVEL);
    send_msg(T48_EMU_HELLO, j, (size_t)k);
    dirty(0, 0, SW, SH);
    last_state[0] = 0;
    next_frame = next_state = 0;
}

static void one_msg(const unsigned char *m, size_t n)
{
    if (!n) return;
    shell_input_us = t48_now_us();
    switch (m[0]) {
    case T48_EMU_KEY: {
        char name[32];
        if (n < 3 || n - 2 >= sizeof name) return;
        memcpy(name, m + 2, n - 2);
        name[n - 2] = 0;
        int code = key_named(name);
        if (code) shell_key(code, m[1] != 0);
        break;
    }
    case T48_EMU_TOUCH:
        if (n >= 6 && L.touch) {
            int x = m[2] | m[3] << 8, y = m[4] | m[5] << 8;
            if (x >= SW) x = SW - 1;
            if (y >= SH) y = SH - 1;
            shell_touch(m[1], x, y);
        }
        break;
    case T48_EMU_HOOK:
        if (n >= 2) shell_hook(m[1] != 0);
        break;
    case T48_EMU_REFRESH:
        hello();
        break;
    }
}

static void read_client(void)
{
    for (;;) {
        ssize_t k = recv(cfd, in + in_len, sizeof in - in_len, MSG_DONTWAIT);
        if (k == 0 || (k < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            logmsg("emulator: disconnected");
            drop_client();
            return;
        }
        if (k < 0) return;
        in_len += (size_t)k;
        size_t at = 0;
        while (in_len - at >= 4) {
            uint32_t len = in[at] | in[at + 1] << 8 | in[at + 2] << 16 | (uint32_t)in[at + 3] << 24;
            if (len > sizeof in - 4) { drop_client(); return; }
            if (in_len - at - 4 < len) break;
            one_msg(in + at + 4, len);
            if (cfd < 0) return;
            at += 4 + len;
        }
        memmove(in, in + at, in_len - at);
        in_len -= at;
    }
}

static int web_init(void)
{
    sock_path = opt.emu;
    t46 = opt.model && !strcmp(opt.model, "t46s");
    if (opt.model && !t46 && strcmp(opt.model, "t48s")) { fprintf(stderr, "t48-sim: --model is t48s or t46s\n"); return -1; }
    fb = calloc((size_t)APP_W * APP_H, sizeof *fb);
    if (!fb) return -1;
    L.turned = 0;   /* the T46S's panel is upside down; the browser shows it the right way up */
    if (t46) shell_screen_is(480, 272, 0, 1);
    else shell_screen_is(APP_W, APP_H, !opt.no_touch, opt.no_touch);

    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if (strlen(sock_path) >= sizeof a.sun_path) { fprintf(stderr, "t48-sim: socket path too long\n"); return -1; }
    strcpy(a.sun_path, sock_path);
    unlink(sock_path);
    lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (lfd < 0 || bind(lfd, (struct sockaddr *)&a, sizeof a) < 0 || listen(lfd, 2) < 0) {
        perror(sock_path);
        return -1;
    }
    logmsg("emulator: screen on %s", sock_path);
    return 0;
}

static void web_flush(const uint32_t *src, int stride, int sw, int sh, int x, int y, int w, int h)
{
    fit_put(fb, SW * 4, SW, SH, 32, 0, src, stride, sw, sh, x, y, w, h);
    if (sw == SW && sh == SH) dirty(x, y, w, h);
    else dirty(0, 0, SW, SH);
}

static int web_fds(struct pollfd *p, int max)
{
    int n = 0;
    if (n < max && lfd >= 0) { p[n].fd = lfd; p[n++].events = POLLIN; }
    if (n < max && cfd >= 0) { p[n].fd = cfd; p[n++].events = (short)(POLLIN | (out_off < out_len ? POLLOUT : 0)); }
    return n;
}

static void web_handle(const struct pollfd *p, int n)
{
    for (int i = 0; i < n; i++) {
        if (!p[i].revents) continue;
        if (p[i].fd == lfd) {
            int c = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (c < 0) continue;
            drop_client();
            cfd = c;
            logmsg("emulator: connected");
            hello();
        } else if (p[i].fd == cfd) {
            if (p[i].revents & POLLOUT) out_flush();
            if (cfd >= 0 && p[i].revents & (POLLIN | POLLHUP | POLLERR)) read_client();
        }
    }
}

static int web_timeout(long long now)
{
    long long t = next_state;
    if (cfd >= 0 && dx1 > dx0 && out_off == out_len && next_frame < t) t = next_frame;
    return t > now ? (int)(t - now) : 0;
}

static void web_tick(long long now)
{
    if (cfd >= 0 && dx1 > dx0 && out_off == out_len && now >= next_frame) {
        send_rect();
        next_frame = now + FRAME_MS;
    }
    if (now >= next_state) {
        next_state = now + STATE_MS;
        if (cfd >= 0) {
            char s[sizeof last_state];
            state_json(s, sizeof s);
            if (strcmp(s, last_state)) {
                strcpy(last_state, s);
                send_msg(T48_EMU_STATE, s, strlen(s));
            }
        }
    }
}

static void web_fini(void)
{
    drop_client();
    if (lfd >= 0) { close(lfd); unlink(sock_path); }
}

const struct backend be_web = {"emulator", web_init, web_flush, web_fds, web_handle, web_timeout, web_tick, web_fini, NULL, NULL, NULL};
