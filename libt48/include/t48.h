// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * libt48: the small library apps for the T48 firmware link statically.
 * Drawing into a 32-bit surface, built-in fonts, a small JSON reader, and the
 * app side of the app protocol (screen buffer, keys, touch, timers).
 *
 * A minimal app:
 *
 *     if (t48_app_init() < 0) return 1;
 *     t48_surface *s = t48_screen();
 *     t48_fill(s, 0, 0, s->w, s->h, T48_RGB(0, 0, 0));
 *     t48_text(s, 20, 20, &t48_font_big, T48_RGB(255, 255, 255), "Hello");
 *     t48_damage_all();
 *     t48_event ev;
 *     while (t48_poll(&ev, -1) >= 0)
 *         if (ev.type == T48_EV_QUIT) break;
 *
 * A game draws whole pictures and flips them instead: see t48_flip() below.
 */
#ifndef T48_H
#define T48_H

#include <stddef.h>
#include <stdint.h>
#include "t48_proto.h"

/* ---------- surfaces and drawing ---------- */

typedef struct t48_surface {
    uint32_t *px;   /* 0x00RRGGBB */
    int w, h;
    int stride;     /* in pixels */
} t48_surface;

#define T48_RGB(r, g, b) ((uint32_t)(((r) << 16) | ((g) << 8) | (b)))

/* Everything clips to the surface. */
void t48_fill(t48_surface *s, int x, int y, int w, int h, uint32_t c);
/* a see-through fill: a is 0 (nothing) to 255 (solid) */
void t48_fill_alpha(t48_surface *s, int x, int y, int w, int h, uint32_t c, unsigned a);
/* a one-pixel outline */
void t48_rect(t48_surface *s, int x, int y, int w, int h, uint32_t c);
/* a filled box with rounded, smoothed corners of radius r */
void t48_round_fill(t48_surface *s, int x, int y, int w, int h, int r, uint32_t c);
/* copy sw x sh pixels (rows sstride pixels apart) to x, y */
void t48_blit(t48_surface *s, int x, int y, const uint32_t *src, int sw, int sh, int sstride);
/* the same with every pixel drawn as n x n (n 1 to 4): a small picture made to fill the screen */
void t48_blit_scaled(t48_surface *s, int x, int y, const uint32_t *src, int sw, int sh, int sstride, int n);
/* mix colour c over d; a is 0 to 255 */
uint32_t t48_mix(uint32_t d, uint32_t c, unsigned a);
/* scale a colour towards black by num/den */
uint32_t t48_dim(uint32_t c, int num, int den);

/* ---------- text ---------- */

typedef struct t48_glyph { short adv, w, h, xoff, yoff; unsigned off; } t48_glyph;
typedef struct t48_font {
    short ascent, height;
    const t48_glyph *g;        /* ASCII 32 to 126 */
    const unsigned char *a;    /* 8-bit coverage */
} t48_font;

/* The faces in use. They follow the theme (below), so take a face's height
 * when drawing, not once at start. */
extern t48_font t48_font_tiny;    /* 12 px fixed width */
extern t48_font t48_font_small;   /* 15 px */
extern t48_font t48_font_normal;  /* 19 px */
extern t48_font t48_font_bold;    /* 19 px bold */
extern t48_font t48_font_mono;    /* 15 px fixed width */
extern t48_font t48_font_head;    /* 26 px bold */
extern t48_font t48_font_big;     /* 40 px bold */
extern t48_font t48_font_huge;    /* 104 px bold; digits, colon, dot, minus and space only */

/* A family: the eight faces, in the order of T48_FACE_*. B612 is in every
 * program. The shell has the others and hands them to apps in the font file
 * (docs/app-protocol.md), so an app does not carry them. */
typedef struct t48_font_family { char name[16]; t48_font face[T48_FACES]; } t48_font_family;
extern const t48_font_family t48_fonts_b612, t48_fonts_plex, t48_fonts_figtree;
void t48_fonts_use(const t48_font_family *f);

/* Text with its top at y. Returns the x after the last character. ASCII only;
 * anything else is drawn as '?'. */
int t48_text(t48_surface *s, int x, int y, const t48_font *f, uint32_t c, const char *str);
int t48_text_width(const t48_font *f, const char *str);
/* cut to maxw pixels, ending in ".." if cut */
void t48_text_fit(t48_surface *s, int x, int y, int maxw, const t48_font *f, uint32_t c, const char *str);
void t48_text_centre(t48_surface *s, int cx, int y, const t48_font *f, uint32_t c, const char *str);
void t48_text_right(t48_surface *s, int rx, int y, const t48_font *f, uint32_t c, const char *str);

/* ---------- the theme ---------- */

/* The look the owner chose (Settings, Screen, Theme): colours by what they are
 * for, shapes, and the font family. An app started by the shell is given it,
 * and again when it changes (T48_EV_THEME: draw everything again). The
 * keyboard, the parts below and the fonts follow it by themselves; an app that
 * takes its own colours from t48_theme_now() matches too. Until the shell
 * says otherwise it is Switchboard. */
typedef struct t48_msg_theme t48_theme;
const t48_theme *t48_theme_now(void);
extern const t48_theme t48_themes[];          /* every theme there is */
extern const int t48_theme_count;
const t48_theme *t48_theme_named(const char *name);   /* NULL: no such theme */
/* Make this the theme: the colours, the keyboard and, if fonts is not NULL, the faces. */
void t48_theme_use(const t48_theme *t, const t48_font_family *fonts);

/* ---------- parts in the theme's look ---------- */

/* What the shell's own screens are made of, for an app that wants to look like
 * them. Each draws on s in the current theme. */
#define T48_UI_HEAD_H 48                      /* the header, and a tag, on a screen the size of the T48S's */
#define T48_UI_TAG_H 34
/* A small screen (the T46S's 480x272): the same parts, sized for it. The type
 * is the same size, as the two screens have the same pixels to the inch; what
 * shrinks is the room around it. t48_app_init() turns this on for a screen
 * smaller than 800x480. */
void t48_ui_small(int on);
int t48_ui_is_small(void);
int t48_ui_head_h(void);                      /* the header's height now: 48, or 30 */
int t48_ui_tag_h(void);                       /* 34, or 26 */
#define T48_UI_BAR_H 28                       /* the soft keys' labels */
enum { T48_UI_PLAIN, T48_UI_FIRST, T48_UI_GO, T48_UI_STOP, T48_UI_LIT, T48_UI_OFF };   /* what a button is for */
typedef struct t48_ui_ink { uint32_t text, dim, faint; } t48_ui_ink;

/* fill the surface; later parts mix with this ground where the theme asks */
void t48_ui_clear(t48_surface *s, uint32_t ground);
uint32_t t48_ui_ground(void);
void t48_ui_ground_is(uint32_t ground);       /* the same without filling: what is under the parts drawn next */
/* the header: the screen's name, the time, a way back (a touch left of x 130)
 * or a lamp (T48_UI_GO, T48_UI_LIT, T48_UI_STOP; 0: none) */
void t48_ui_header(t48_surface *s, const char *title, int back, int lamp);
void t48_ui_header_ground(t48_surface *s);
/* a button. The labels "<x", "+", "-", "^" and "v" are drawn as marks */
void t48_ui_btn(t48_surface *s, int x, int y, int w, int h, const char *label, int role);
void t48_ui_key(t48_surface *s, int x, int y, int w, int h, const char *label);   /* a key of a number pad */
void t48_ui_panel(t48_surface *s, int x, int y, int w, int h);                    /* a quiet box that holds something */
/* the ground of one row of a list, and the inks to write on it */
void t48_ui_row(t48_surface *s, int x, int y, int w, int h, int selected, t48_ui_ink *ink);
int t48_ui_tag(t48_surface *s, int x, int y, const char *text, int role);         /* a state: a lamp and a word, no box; the x after it */
int t48_ui_tag_width(const char *text);
void t48_ui_switch(t48_surface *s, int rx, int y, int h, int on, int selected);   /* On or Off, its right edge at rx */
void t48_ui_level(t48_surface *s, int x, int y, int w, int h, int level, int max, int disabled, int selected);
void t48_ui_lamp(t48_surface *s, int x, int y, uint32_t colour);
/* dir: -1 points left, 1 right, -2 up, 2 down; size is half its length, t its weight */
void t48_ui_chevron(t48_surface *s, int cx, int cy, int size, int dir, int t, uint32_t c);
/* a box over the dimmed screen (tone: T48_UI_PLAIN, T48_UI_LIT, T48_UI_STOP), the
 * same with the screen left showing, and the inks and buttons to use inside */
void t48_ui_dialog(t48_surface *s, int x, int y, int w, int h, int tone);
void t48_ui_popup(t48_surface *s, int x, int y, int w, int h, int tone);
void t48_ui_dialog_ink(t48_ui_ink *ink);
void t48_ui_dialog_btn(t48_surface *s, int x, int y, int w, int h, const char *label, int role);
int t48_ui_notice(t48_surface *s, int x, int y, const char *text, int role);      /* a wide tag; the x after it */
int t48_ui_notice_width(const char *text);
void t48_ui_notice_tight(int on);             /* notices in the small face, until turned off */
void t48_ui_tile(t48_surface *s, int x, int y, int w, int h, int selected, t48_ui_ink *ink);
void t48_ui_icon(t48_surface *s, int x, int y, int size, const char *letter);     /* a square with a letter, or "+" */
/* What the four soft keys do, along the bottom edge of s, each label above its
 * key: label[i] NULL or "" for a key that does nothing, role[i] as for a button
 * (role NULL: all plain). The labels "<x", "+" and "-" are drawn as marks. */
void t48_ui_softkeys(t48_surface *s, const char *const label[4], const int role[4]);

/* ---------- images ---------- */

/* Load a binary PPM (P6, 8 bits per channel). 0, or -1 if it cannot be read.
 * The surface's pixels are malloc'd: free(img->px) when done. */
int t48_load_ppm(const char *path, t48_surface *img);
/* Write a surface to a file: PNG if the name ends in .png, otherwise PPM. */
int t48_save(const t48_surface *s, const char *path);

/* ---------- a small JSON reader ---------- */

/* Works on text in memory from p to e without copying it. Values are returned
 * as pointers into the text. The text must be NUL terminated at or after e. */
const char *t48_json_get(const char *obj, const char *e, const char *key);  /* member of an object, or NULL */
int t48_json_num(const char *v, const char *e, double *out);               /* 1 if v is a number */
int t48_json_str(const char *v, const char *e, char *out, size_t n);       /* 1 if v is a string */
int t48_json_true(const char *v, const char *e);
const char *t48_json_first(const char *arr, const char *e);                /* first element, or NULL */
const char *t48_json_next(const char *v, const char *e);                   /* the one after v, or NULL */

/* ---------- TLS through the firmware's helper ---------- */

/* TLS without carrying it (level 12; docs/tls.md): the firmware's helper,
 * t48-tls, makes the connection and does the TLS; the app gets a plain
 * socket, and writes and reads it as if the server spoke plain text. All
 * options may be 0 or NULL: then the server is checked against the phone's
 * CA list, by the host's name, TLS 1.2 or 1.3, within 10 s.
 *
 *     t48_tls_opts o = {0};
 *     o.pin = camera_fingerprint;          // a camera's own self-signed certificate
 *     int fd = t48_tls_connect("192.168.1.75", "443", &o, &info, err, sizeof err);
 *     ... write a request to fd, read the answer ...
 *     t48_tls_close(fd);
 *
 * info (may be NULL) says how it went: the version, cipher, protocol chosen by
 * ALPN, and the SHA-256 fingerprint of the server's certificate, which an app
 * can keep and pass as pin next time (trust on first use). On failure: -1, the
 * reason in err, and its kind in info->failure (resolve, connect, handshake,
 * verify, pin, config). t48_tls_ok() is 0 when the phone has no helper. */
typedef struct {
    const char *ca;       /* a PEM file of CAs to trust; NULL: the phone's */
    const char *pin;      /* trust only a certificate with this SHA-256 fingerprint (hex, colons allowed), whoever signed it */
    int insecure;         /* check nothing about the server: encrypted, to whoever answers */
    const char *sni;      /* the name sent and checked; NULL: host */
    int no_sni;           /* send no name, check no name */
    const char *alpn;     /* "h2,http/1.1": protocols to offer */
    int tls13;            /* TLS 1.3 only */
    int tls12;            /* TLS 1.2 only */
    const char *cert, *key;   /* a client certificate and its key, PEM files */
    int timeout_s;        /* connecting and the handshake; 0: 10 */
} t48_tls_opts;
typedef struct {
    char version[16], cipher[64], alpn[32], fingerprint[65];
    char failure[16];
} t48_tls_info;
int t48_tls_ok(void);
int t48_tls_connect(const char *host, const char *port, const t48_tls_opts *o, t48_tls_info *info, char *err, size_t errn);
/* The same on a TCP connection the app has made itself (through a proxy, or after a protocol's own
 * STARTTLS): the helper takes it over, and tcp is closed here when it has. host names the server. */
int t48_tls_wrap(int tcp, const char *host, const t48_tls_opts *o, t48_tls_info *info, char *err, size_t errn);
void t48_tls_close(int fd);

/* ---------- an HTTP client (docs/tls.md#http) ---------- */

/* HTTP/1.1, GET, POST or any method, to http:// or https:// (through the
 * TLS helper, with these options; NULL: the phone's CA list). The connection
 * is kept open between requests to the same server. A login in the address
 * (http://user:password@host/) is sent as Basic or Digest, as the server
 * asks. Redirects are not followed: the status and Location are yours.
 * One request at a time per t48_http, from one thread.
 *
 *     t48_http *h = t48_http_new(NULL, 10000, 0);
 *     t48_http_reply r;
 *     if (t48_http_get(h, "https://api.example.org/v1/thing", &r, err, sizeof err) == 200) use(r.body, r.len);
 *     t48_http_post(h, url, "application/json", json, strlen(json), &r, err, sizeof err);
 *     t48_http_free(h);
 */
typedef struct t48_http t48_http;
typedef struct {
    int status;
    char *body;          /* NUL terminated, len bytes; good until the next request on the same t48_http */
    size_t len;
    const char *head;    /* the status line and headers, a line each */
} t48_http_reply;
/* timeout_ms: for each request (0: 10 s); max_body: a bigger answer fails (0: 8 MB) */
t48_http *t48_http_new(const t48_tls_opts *tls, int timeout_ms, size_t max_body);
/* The status, or -1 with why in err. headers: more lines, each ending \r\n, or NULL. */
int t48_http_request(t48_http *h, const char *method, const char *url, const char *headers, const void *body, size_t len,
                     t48_http_reply *reply, char *err, size_t errn);
int t48_http_get(t48_http *h, const char *url, t48_http_reply *reply, char *err, size_t errn);
int t48_http_post(t48_http *h, const char *url, const char *content_type, const void *body, size_t len, t48_http_reply *reply,
                  char *err, size_t errn);
/* a header of the last reply, or NULL; good until the next call */
const char *t48_http_header(t48_http *h, const char *name);
/* how the last https:// connection was made: its certificate's fingerprint, to pin next time */
const t48_tls_info *t48_http_tls_info(const t48_http *h);
void t48_http_close(t48_http *h);   /* the connection now; the next request opens another */
void t48_http_free(t48_http *h);
int t48_http_parse_url(const char *url, int *tls, char *host, size_t hn, char *port, size_t pn, char *path, size_t pathn);

/* ---------- a WebSocket client: ws://, and wss:// through the TLS helper ---------- */

typedef struct t48_ws t48_ws;
enum { T48_WS_TEXT = 1, T48_WS_BINARY = 2 };
/* A whole message. Text is NUL terminated (data[len] is 0); data is valid
 * only during the call, and the callback may change it in place. */
typedef void (*t48_ws_cb)(void *ctx, int type, unsigned char *data, size_t len);

/* Connect to ws://host[:port][/path] or wss://... (through the TLS helper, the
 * phone's CA list; t48_ws_open_tls for other options) and upgrade. Waits up to timeout_ms
 * (a name lookup may take longer; addresses do not). Messages bigger than
 * max_msg are dropped. NULL on failure, with a short reason in err. Call
 * t48_ws_read once straight away: frames may have come with the answer. */
t48_ws *t48_ws_open(const char *url, int timeout_ms, size_t max_msg, char *err, size_t errn);
t48_ws *t48_ws_open_tls(const char *url, const t48_tls_opts *tls, int timeout_ms, size_t max_msg, char *err, size_t errn);
/* for t48_watch_fd */
int t48_ws_fd(const t48_ws *ws);
/* Take what has arrived and call cb for each whole message; pings are
 * answered here. 0, or -1 when the connection has ended (then t48_ws_close). */
int t48_ws_read(t48_ws *ws, t48_ws_cb cb, void *ctx);
int t48_ws_send_text(t48_ws *ws, const char *text, size_t len);
void t48_ws_close(t48_ws *ws);
/* split a ws:// or wss:// address: 1 if it is one (port 80 or 443 unless given) */
int t48_ws_parse_url(const char *url, char *host, size_t hn, int *port, char *path, size_t pn);

/* ---------- an on-screen keyboard ---------- */

/* A full-screen text editor: touch keys, and multi-tap on the keypad (2 is
 * a b c 2; # steps abc, ABC, 123; X rubs out; OK is Done). The caller keeps
 * its own event loop: open it, draw it, pass keys and touches in, and draw
 * again whenever one of the calls returns T48_KBD_REDRAW. */
enum { T48_KBD_PASSWORD = 1,   /* never drawn in full: stars, but for the character just typed */
       T48_KBD_DIGITS = 2 };   /* start on the numbers, and the keypad types digits */
enum { T48_KBD_NOTHING = 0, T48_KBD_REDRAW, T48_KBD_DONE, T48_KBD_CANCEL };

typedef struct t48_kbd {
    char title[96];
    char text[200];
    int len, cur, max, flags;
    int page, shift, mode;           /* touch page; shift 0, once, locked; keypad abc, ABC, 123 */
    int tap_key, tap_n;              /* multi-tap in progress */
    long long tap_until, reveal_until, flash_until;
    int flash;
    int w, h;                        /* the surface last drawn on */
} t48_kbd;

/* The keyboard's colours and shapes. They follow the theme; an app may set its own after. */
typedef struct t48_kbd_look {
    uint32_t bg, field, field_text, label;   /* the ground, the box typed into and its ink, the title */
    uint32_t key, side, text, dim;           /* a letter key, a key that is not a letter, their ink, "Space" */
    uint32_t accent, on_accent, cursor;      /* Done and Caps; the cursor */
    uint32_t edge;                           /* the colour of the outline or the lip */
    int edge_kind;                           /* 0 none, 1 a one-pixel outline, 2 a lip under the key */
    int radius;
} t48_kbd_look;
extern t48_kbd_look t48_kbd_style;

/* 1: there is no touch screen. The keyboard then draws no touch keys: it shows
 * what each key of the keypad types, and the soft keys are the mode, rub out,
 * Cancel and Done (pass T48_KEY_SOFT1 to 4 to t48_kbd_key). t48_app_init() sets it. */
extern int t48_kbd_keys_only;

/* max is the longest text allowed (up to 199) */
void t48_kbd_open(t48_kbd *k, const char *title, const char *text, int max, int flags);
void t48_kbd_draw(t48_kbd *k, t48_surface *s);          /* fills the whole surface */
int t48_kbd_key(t48_kbd *k, int code, int down);        /* T48_KEY_* */
int t48_kbd_touch(t48_kbd *k, int state, int x, int y);
int t48_kbd_timeout(const t48_kbd *k);                  /* ms until t48_kbd_tick is wanted, -1: never */
int t48_kbd_tick(t48_kbd *k);
const char *t48_kbd_text(const t48_kbd *k);

/* ---------- the app side of the protocol ---------- */

enum {
    T48_EV_NONE = 0,   /* t48_poll timed out */
    T48_EV_KEY,        /* key: T48_KEY_*, state: 1 pressed, 0 released */
    T48_EV_TOUCH,      /* state: T48_TOUCH_*, x, y in pixels */
    T48_EV_PAUSE,      /* off the screen: stop drawing, close network connections */
    T48_EV_RESUME,     /* in front again: redraw everything */
    T48_EV_QUIT,       /* leave now */
    T48_EV_TIMER,      /* id: the timer that fired */
    T48_EV_FD,         /* id: a watched descriptor is readable */
    T48_EV_THEME,      /* the owner changed the look (t48_theme_now): draw everything again */
    T48_EV_FLIPPED,    /* a t48_flip() is on the screen. frame: the screen's refreshes, counted; time_us: when */
    T48_EV_CALL,       /* level 7: state 1, a call is ringing (t48_call_number, t48_call_name); 0, it has gone */
    T48_EV_PORT,       /* level 8: a serial port came (state 1) or went (state 0). id: the port's (t48_ports) */
    T48_EV_ACCOUNT,    /* level 11: one of the app's SIP accounts changed. id: its slot, state: T48_ACCOUNT_* */
    T48_EV_SIP_NOTIFY, /* level 11: a NOTIFY came to one of them. id: its slot; t48_sip_notify(ev) */
    T48_EV_SIP_RESPONSE, /* level 11: a request's final answer. id: its token, state: the status (0 not sent); t48_sip_reason(ev) */
    T48_EV_APPCALL,    /* level 11: the app's own call changed. state: T48_APPCALL_*, id: its account; t48_appcall_*() */
    T48_EV_MCAST,      /* level 11: its multicast group changed. state: T48_MCAST_*, id: 1 while a stream comes in; t48_mcast_*() */
    T48_EV_OPENED,     /* level 12: the owner opened one of the app's notifications: t48_opened_action() */
};

typedef struct t48_event {
    int type;
    int key, state;
    int x, y;
    int id;
    long long time_us;   /* KEY, TOUCH, FLIPPED: when, on the clock of t48_now_us(); 0 from a shell older than level 3 */
    unsigned frame;      /* FLIPPED */
} t48_event;

/* Connect to the shell that started us and map the screen. 0, or -1 (not
 * started by a shell, or the shell speaks a protocol we cannot). */
int t48_app_init(void);
/* Notifications (level 12; docs/app-protocol.md#notifications): something
 * happened, at a level T48_NOTE_INFO to T48_NOTE_URGENT, with a sound
 * T48_NOTE_SOUND_* as a hint. The shell shows it as the owner wants: listed, on
 * the idle screen and the message lamp, a banner, a sound, or the app opened.
 * id is the app's own: the same id again updates it. action comes back as
 * T48_EV_OPENED when it is opened. ttl_s: how long it stays listed, 0 until it
 * is seen. picture: NULL, or the name of a binary PPM (P6) the app has written
 * in its own folder ($T48_APP_DATA), up to 4096 x 4096, which the shell reads
 * at once and shows small beside it (a camera's still): write the next one
 * under the same name only after sending. Nothing happens on a shell older
 * than level 12 (t48_note_ok). */
int t48_note_ok(void);
void t48_note(unsigned id, int level, int sound, const char *title, const char *text, const char *action, unsigned ttl_s,
              const char *picture);
void t48_note_cancel(unsigned id);
/* After T48_EV_OPENED: the action of the notification that was opened; good until the next */
const char *t48_opened_action(void);


/* An app's agent (level 12): the program a manifest names as "agent", which
 * the shell runs in the background while the owner lets it ("background"
 * permission). It has no screen: connect with this instead of t48_app_init,
 * then t48_poll, t48_timer, t48_watch_fd, t48_setting and t48_notify work as
 * for an app. T48_EV_QUIT: leave. 0, or -1 if not started as an agent. */
int t48_agent_init(void);
int t48_is_agent(void);

/* The screen. Draw into it, then say what changed. It is 800x480, the T48S's,
 * whatever the phone: on a smaller screen the shell fits the picture to it.
 * An app whose manifest says "screen": "any" gets the screen's own size
 * instead (480x272 on a T46S) and must lay itself out from w and h. */
t48_surface *t48_screen(void);
/* What there is to press with (level 6; a shell older than that: touch, no soft
 * keys). A phone without touch has four soft keys under the screen, which come
 * as T48_KEY_SOFT1 to 4: say what they do along the bottom edge (t48_ui_softkeys). */
int t48_has_touch(void);
int t48_has_softkeys(void);
void t48_damage(int x, int y, int w, int h);
void t48_damage_all(void);
/* Wait up to timeout_ms (-1: for ever) for the next event. Returns 1 with an
 * event, 0 on a timeout, -1 when the shell has gone (the app should exit). */
int t48_poll(t48_event *ev, int timeout_ms);
/* Timers, numbered 0 to 7. period_ms 0 stops one. A repeating timer that falls
 * behind skips the fires it missed. */
void t48_timer(int id, int period_ms, int repeat);
/* Have t48_poll report when fd is readable (up to 8; -1 on too many). */
int t48_watch_fd(int fd, int id);
void t48_unwatch_fd(int fd);
/* A setting from the app's manifest as the owner has set it, or def. */
const char *t48_setting(const char *key, const char *def);
/* After T48_EV_PAUSE: tell the shell we are ready to be frozen (optional). */
void t48_paused(void);
/* The socket itself, for apps with their own poll loop. */
int t48_fd(void);
/* Milliseconds from a clock that never jumps. */
long long t48_now_ms(void);
long long t48_now_us(void);   /* the same clock in microseconds: the one events are timed on */

/* ---------- flipping: whole pictures, shown without tearing ---------- */

/* For games and anything else that draws the whole screen many times a
 * second. The shell lends pictures of the screen ("flip buffers"); draw all
 * of one, call t48_flip(), and it goes on the screen whole at the next
 * refresh. On the phone the screen is pointed at the buffer: no copy.
 *
 *     t48_surface *s = t48_flip_start();
 *     if (!s) ...                          the shell is older than level 3: use t48_screen() and t48_damage()
 *     for (;;) {
 *         while (t48_poll(&ev, 0) > 0) ... keys, touches, PAUSE, QUIT
 *         draw all of s
 *         s = t48_flip();                  waits if the last one is not on the screen yet
 *     }
 *
 * t48_flip() keeps time with the screen, so the loop above runs at the
 * refresh rate or a whole fraction of it. The surface it returns holds an
 * older picture, not the last: draw everything, or keep track. Each flip also
 * comes back as T48_EV_FLIPPED. After T48_EV_PAUSE stop flipping and wait in
 * t48_poll() for T48_EV_RESUME; the shell puts the last picture back itself. */
t48_surface *t48_flip_start(void);    /* the first buffer to draw into; NULL: this shell cannot flip */
t48_surface *t48_flip(void);          /* show what was drawn; the buffer to draw next */
void t48_flip_wait(void);             /* until the last t48_flip() is on the screen */
/* Back to t48_screen() and t48_damage(): the next t48_damage() takes the screen,
 * and the next t48_flip() takes it back. */
void t48_flip_stop(void);
int t48_flip_period_us(void);         /* one refresh of the screen, in microseconds (14746 on the T48S); 0: cannot flip */

/* ---------- sound (level 4) ----------
 *
 * For an app whose manifest has the "audio-out" permission. One format: 16000
 * samples a second, one channel, signed 16-bit (t48_resample turns other
 * sound into it). Samples go straight into memory shared with the audio
 * service; nothing is sent.
 *
 *     if (t48_sound_open() == 0) t48_sound_write(samples, n);
 *
 * It comes from the loudspeaker at the owner's Apps volume (the volume keys,
 * while the app is in front), unless the app holds its own volume (below).
 * A call silences it and it comes back after.
 * Off the screen the app is silent. In both cases, and in the simulator,
 * writing goes on working at the same pace, into nothing: an app need not
 * know. An app that stops writing is silence. */
int t48_sound_open(void);                         /* 0, or -1: no sound for this app (no permission, or an older shell) */
void t48_sound_close(void);
/* Write n samples, waiting for room. Returns n, or -1 if sound is not open. */
int t48_sound_write(const int16_t *samples, int n);
/* The same without waiting: as many as there is room for now. Returns how many. */
int t48_sound_put(const int16_t *samples, int n);
int t48_sound_free(void);                         /* how many t48_sound_put would take now */
int t48_sound_queued(void);                       /* samples written and not yet taken */
/* How many samples may wait (default 1024, 64 ms; 320 to 4096). Fewer is less
 * delay; too few and a late app leaves a gap. The service takes 320 at a time. */
void t48_sound_buffer(int samples);
/* From a sample written now to the loudspeaker, in microseconds, to within 10 ms. */
int t48_sound_latency_us(void);
int t48_sound_playing(void);                      /* 1: heard now. 0: held by a call, off the screen, or no audio service */
unsigned t48_sound_dry(void);                     /* times the queue ran empty while playing: a count of gaps, and of sounds that ended */
int t48_sound_rate(void);                         /* 16000 */
/* Level 10: hold the app's own volume. After the first call its sound plays at
 * this level, 0 (silent) to T48_VOLUME_MAX (15, a full-scale sample on the
 * loudspeaker's limit), while it is in front, whatever the owner's Apps volume;
 * and the volume keys come to it as T48_KEY_VOLUP and T48_KEY_VOLDOWN instead
 * of changing that. Call it again with each change. The app keeps the level
 * (a setting, a file in its folder) and shows it: the shell shows nothing.
 * An older shell ignores it, and keeps the keys. */
void t48_sound_volume(int level);
int t48_volume_own(void);                         /* 1: the shell lets this app hold its own volume (level 10) */

/* ---------- microphone (level 7) ----------
 *
 * For an app whose manifest has the "audio-in" permission. The same format as
 * sound: 16000 samples a second, one channel, signed 16-bit, from the
 * microphone in the phone's base. Samples come through memory shared with the
 * audio service.
 *
 *     if (t48_mic_open() == 0) n = t48_mic_read(samples, 320);
 *
 * The microphone is on from t48_mic_open() to t48_mic_close(), while the app
 * is in front: off the screen nothing arrives, and it starts again by itself
 * on return. A call pauses the app. In the simulator without an audio service
 * nothing arrives. */
int t48_mic_open(void);                           /* 0, or -1: no microphone for this app (no permission, or an older shell) */
void t48_mic_close(void);
/* Up to max samples that have arrived, without waiting. Returns how many (0:
 * none yet), or -1 if the microphone is not open. */
int t48_mic_read(int16_t *samples, int max);
int t48_mic_available(void);                      /* how many t48_mic_read would give now */
/* Wait until n samples have arrived or timeout_ms has passed. Returns how many there are. */
int t48_mic_wait(int n, int timeout_ms);
int t48_mic_live(void);                           /* 1: the microphone is heard now. 0: off, held, or no audio service */
unsigned t48_mic_lost(void);                      /* samples lost to reading too slowly, since t48_mic_open */
int t48_mic_rate(void);                           /* 16000 */

/* ---------- the phone keys (level 7) ----------
 *
 * For an app whose manifest has the "override-phone" permission. While it is
 * in front, lifting the handset and the phone keys come to it as key events
 * instead of starting a call:
 *
 *     T48_KEY_HOOK      down: the handset lifted, up: put down
 *     T48_KEY_SPEAKER, HEADSET, MUTE, HOLD, TRANSFER, REDIAL, MESSAGE    each press and release
 *
 * A handset already lifted when the app starts or comes back to the front is
 * sent as T48_KEY_HOOK down. A pause means every phone key is up: anything
 * the app was holding down because of one ends there. Home (a long press on
 * X) is always the shell's, and the volume keys are unless the app holds its
 * own volume (t48_sound_volume).
 *
 * t48_audio_route() moves the app's sound and microphone to the handset or
 * headset and back to the loudspeaker (T48_ROUTE_*). Off the screen they go
 * back to the loudspeaker by themselves, and stay there until it asks again.
 *
 * Calls. A call that comes in does not pause the app. One that calls
 * t48_calls_take(1) gets T48_EV_CALL, state 1, when one rings, and shows it
 * however suits it, then answers or rejects it; the ringer is silent until
 * t48_call_ring(1). Answering hands the screen to the phone for the call and
 * pauses the app until it ends. T48_EV_CALL state 0 says it stopped ringing
 * (answered, rejected, or the caller gave up). An app that has not called
 * t48_calls_take(1) has every call rejected while it is in front: the caller
 * hears busy, and the call list has it as missed. A radio, say, can wait for
 * the end of a transmission before it shows the call. */
int t48_phone_keys(void);                         /* 1: this app has the phone keys (permission, and a shell at level 7) */
void t48_audio_route(int route);                  /* T48_ROUTE_SPEAKER, T48_ROUTE_HANDSET or T48_ROUTE_HEADSET */
void t48_calls_take(int on);                      /* 1: this app shows incoming calls; 0: they are rejected (the default) */
const char *t48_call_number(void);                /* the ringing call's number, "" if none */
const char *t48_call_name(void);                  /* its name, "" if none */
void t48_call_answer(int route);                  /* answer it, on T48_ROUTE_* */
void t48_call_reject(void);                       /* turn it away: the caller hears busy */
void t48_call_ring(int on);                       /* sound (1) or silence (0) the ringer */

/* ---------- lamps (level 5) ----------
 *
 * For an app whose manifest has the "lamps" permission, while it is in front:
 * T48_LAMP_MESSAGE (red, top right of the case), and the lamps in three keys,
 * top to bottom T48_LAMP_HEADSET (green), T48_LAMP_MUTE (red) and
 * T48_LAMP_SPEAKER (green). Levels are 0 to 255 and look evenly spaced. The
 * message lamp is on or off (on from 128) and slow: use it for the odd flash.
 * A mask is 1 << lamp, or several of them.
 *
 *     t48_lamp_pulse(1 << T48_LAMP_MUTE, 255, 200);       a flash that dies away in 200 ms
 *
 * Two ways to move them. Set levels yourself, as often as you draw; or hand
 * the shell a pattern of fades and it runs it without another message. A lamp
 * you have set is yours until you release it. T48_EV_PAUSE takes them all
 * back (a call, Home): set them again after T48_EV_RESUME. On an older shell,
 * or without the permission, these do nothing. */
int t48_lamps_ok(void);                           /* 1: this shell lends lamps to apps */
void t48_lamp(int lamp, int level);               /* one lamp, now */
void t48_lamps_set(unsigned mask, const uint8_t *level);   /* several at once: level[T48_LAMPS], those in the mask */
/* From where each lamp is now, a straight fade to each key's level over its
 * ms, in turn (ms 0 jumps); then it stays, or with loop goes round again. Up
 * to T48_LAMP_KEYS keys. A new pattern or level replaces the one running. */
void t48_lamp_pattern(unsigned mask, const struct t48_lamp_key *key, int n, int loop);
void t48_lamp_fade(unsigned mask, int level, int ms);    /* to that level over ms */
void t48_lamp_pulse(unsigned mask, int level, int ms);   /* to that level at once, then down to dark over ms */
void t48_lamps_release(unsigned mask);            /* back to the phone: mute, message waiting and so on */

/* ---------- serial ports (level 8) ----------
 *
 * USB serial adapters plugged into the phone, for an app whose manifest has
 * the "serial" permission (docs/app-protocol.md#serial-ports):
 *
 *     const t48_port *p;
 *     int n = t48_ports(&p);                 // what is plugged in now
 *     int fd = t48_port_open(p[0].id);       // an ordinary terminal, raw, 8N1
 *
 * The list is kept up to date as T48_EV_PORT comes: read it again after one.
 * Choose a port by what it is (vid and pid, product, serial), not by name: the
 * names follow the order they were plugged in. Set the speed with termios
 * (cfsetspeed, tcsetattr), read it from t48_poll with t48_watch_fd, and close
 * it when done. Taken out, reads return 0 or an error and T48_EV_PORT says it
 * went. */
typedef struct t48_port {
    int id;
    unsigned vid, pid;       /* USB vendor and product */
    int iface;               /* the USB interface, for a device with more than one port */
    char name[16];           /* "ttyUSB0", "ttyACM0" */
    char driver[16];         /* "ftdi_sio", "ch341-uart", "cp210x", "pl2303", "cdc_acm" */
    char manufacturer[32], product[32], serial[32];   /* as the device says; empty if it does not */
} t48_port;
int t48_ports_ok(void);                  /* 1: this shell has serial ports for apps (it may still give this one none) */
int t48_ports(const t48_port **list);    /* how many are plugged in, and the list */
/* The port, open and the app's own; or -1 and errno: ENODEV it has gone, EACCES
 * no "serial" permission, EIO it would not open, ENOSYS an older shell. */
int t48_port_open(int id);

/* ---------- the app's own SIP accounts (level 11) ----------
 *
 * For an app whose manifest has the "sip" permission
 * (docs/app-protocol.md#sip-accounts). Up to T48_APP_ACCOUNTS accounts of its
 * own, numbered by the app, registered while it runs and gone when it ends.
 * The phone never uses them for its own calls or shows them.
 *
 *     t48_account a = {.user = "1001", .domain = "pbx.example.org", .password = pw};
 *     t48_account_set(0, &a);                // T48_EV_ACCOUNT follows as it registers
 *     t48_sip_request(0, "MESSAGE", "sip:desk@pbx.example.org",
 *                     "Content-Type: text/plain\r\n", "Hello");   // T48_EV_SIP_RESPONSE with the answer
 *
 * A NOTIFY to one of them outside a call is answered by the phone and comes
 * as T48_EV_SIP_NOTIFY: t48_sip_notify(ev) has its Event, Content-Type and
 * body. Strings must not hold ; < > " or spaces: such an account is refused
 * (T48_ACCOUNT_REFUSED, and t48_account_why says why). These go on while the
 * app is off the screen; a frozen app finds what came waiting for it. */
typedef struct t48_account {
    const char *user, *domain;      /* sip:user@domain; domain is host or host:port */
    const char *auth_user;          /* NULL: user */
    const char *password;           /* NULL: none */
    const char *proxy;              /* an outbound proxy: host, host:port, or a sip: or sips: URI; NULL: none */
    const char *codecs;             /* baresip's names, commas between: "G726-32/8000/1,PCMU/8000/1"; NULL: Opus, G.722, PCMU, PCMA */
    int transport;                  /* T48_TRANSPORT_UDP (0), TCP or TLS */
    int regint;                     /* seconds between registrations, 60 to 86400; 0: 600 */
    const char *contact_params;     /* in the Contact URI of its REGISTERs, semicolons between: "line=1"; NULL: none */
} t48_account;

typedef struct t48_notify {
    int slot;                       /* the account it came to */
    char event[64];                 /* its Event header */
    char content_type[64];          /* its Content-Type, "" if none */
    const char *body;               /* zero-terminated, len bytes before that */
    size_t len;
} t48_notify;

int t48_sip_ok(void);                             /* 1: this shell offers SIP accounts (it may refuse this app) */
void t48_account_set(int slot, const t48_account *a);   /* register it with these details; NULL: remove it */
int t48_account_state(int slot);                  /* T48_ACCOUNT_*, as the shell last said */
const char *t48_account_aor(int slot);            /* "sip:user@domain", "" if none */
const char *t48_account_why(int slot);            /* FAILED: the server's answer; REFUSED: why; else "" */
/* Send a request from an account: NOTIFY, MESSAGE, INFO, OPTIONS or PUBLISH.
 * headers: "Name: value" lines, each ending CRLF (no Content-Length); body may
 * be NULL. Returns its token, which T48_EV_SIP_RESPONSE gives back, or -1 if
 * it is too big or the shell is older. */
int t48_sip_request(int slot, const char *method, const char *uri, const char *headers, const char *body);
/* The NOTIFY a T48_EV_SIP_NOTIFY is about; NULL for any other event. Good
 * until sixteen more have come. */
const t48_notify *t48_sip_notify(const t48_event *ev);
/* the reason phrase of a T48_EV_SIP_RESPONSE, or why it was not sent; good until sixteen more */
const char *t48_sip_reason(const t48_event *ev);

/* The app's own call (level 11, the "sip" permission): one at a time, from
 * one of its accounts, while it is in front. The app draws the call itself;
 * the phone's call screen never shows. T48_EV_APPCALL follows each change:
 * T48_APPCALL_CALLING, RINGING (the far end), UP, and IDLE when it ends or
 * was never made, with the far end's status and why. It is heard on the
 * loudspeaker, or the handset while that is lifted (or where t48_audio_route
 * says, for an app with the phone keys). Leaving the front hangs it up.
 *
 *     t48_dial(0, "800");                    // from account 0
 *     ... T48_EV_APPCALL, state T48_APPCALL_UP ...
 *     t48_dtmf('D');                         // 0-9 * # and A-D, as RFC 2833 events */
void t48_dial(int slot, const char *number);      /* a number at the account's server, or "sip:user@host" */
/* The same, with header lines of the app's in the INVITE: "Name: value", each
 * ending CRLF ("Call-Info: x=1\r\n"); not the phone's own (Via, From, To,
 * Contact, Content-Type and the like). NULL: none. Too many or too long, or
 * one of the phone's: T48_APPCALL_IDLE, and t48_appcall_reason says why. */
void t48_dial_headers(int slot, const char *number, const char *headers);
void t48_hangup(void);
void t48_dtmf(int key);
int t48_appcall_state(void);                      /* T48_APPCALL_* */
const char *t48_appcall_peer(void);               /* who: what was dialled, then the far end's URI */
int t48_appcall_code(void);                       /* IDLE: the status it ended with, 0 if none */
const char *t48_appcall_reason(void);             /* IDLE: why it ended or was not made */

/* Push to talk over multicast (level 11, the "multicast" permission): one
 * IPv4 multicast group at a time, half duplex, while the app is in front.
 * What comes in is heard on the loudspeaker. Talking starts only just after
 * the owner pressed a key or touched the screen (a press starts it, it need
 * not be held), and the Mute lamp is lit while it talks. A call pauses it;
 * leaving the front leaves the group, and it is joined again on return.
 * T48_EV_MCAST follows each change, and t48_mcast_reason says why one was
 * refused.
 *
 *     t48_mcast_join("239.1.2.3:5004", "G726-32", 115);
 *     ... the owner presses the talk key: t48_mcast_talk(1) ... again: t48_mcast_talk(0) */
void t48_mcast_join(const char *group, const char *codec, int pt);   /* pt -1: the codec's own */
void t48_mcast_leave(void);
void t48_mcast_talk(int on);
int t48_mcast_state(void);                        /* T48_MCAST_* */
int t48_mcast_receiving(void);                    /* 1: a stream is coming in */
const char *t48_mcast_from(void);                 /* who sends it: "192.0.2.7:5004" */
const char *t48_mcast_reason(void);               /* why the last request was refused; "" if it was not */

/* Other rates and stereo, in whole numbers and cheaply: 44100 or 48000 stereo
 * to the phone's format costs under 1% of its processor. Down, each output
 * sample is the mean of the input it covers; up, a straight line. Good for
 * games and speech, not for hi-fi. Feed it in pieces of any size. */
typedef struct t48_resampler {
    int rate, channels;
    int32_t step, need, inv, acc, last, p1, p2;
} t48_resampler;
void t48_resample_init(t48_resampler *r, int rate, int channels);   /* 4000 to 96000; 1 or 2 channels, interleaved */
/* in_frames of input (a frame is one sample for each channel) to at most cap samples of output. Returns how many. */
int t48_resample(t48_resampler *r, const int16_t *in, int in_frames, int16_t *out, int cap);
int t48_resample_max(const t48_resampler *r, int in_frames);   /* the most that many frames can give */

#endif
