// SPDX-License-Identifier: AGPL-3.0-or-later
/* An app with SIP accounts of its own (level 11, the "sip"
 * permission), for tests/sip/06-app-accounts.script, which checks what it
 * logs and what tests/small/fakesip.py was sent. The same program without
 * the permission is "nosipapp".
 *
 * At the start it registers two accounts, hs1 and hs2, and asks for a third
 * with a bad user name, which the shell refuses. It logs every change to its
 * accounts, every NOTIFY that comes to them, and answers each NOTIFY with one
 * of its own, from the same account, whose answer it logs too. 1 removes
 * hs2, 2 adds it again with a password its server refuses, 3 sends a request
 * from an account it has not got. 4 calls 800 from hs1, 5 sends the tone D
 * in that call, 6 hangs it up; it logs each change to the call. With the
 * "multicast" permission too: 7 joins 239.1.2.3:5004, G.726-32 as payload
 * type 115, 8 starts and stops talking, 9 leaves, 0 joins 224.0.0.5:5004
 * (refused), and * asks to talk a second and a half later, with no key
 * pressed; it logs each change to the group. X closes it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "t48.h"

static const char *me = "sipapp";
static const char *const states[] = {"off", "registering", "registered", "failed", "refused"};
static const char *const calls[] = {"idle", "calling", "ringing", "up"};
static const char *const groups[] = {"off", "listening", "talking", "paused"};

static void draw(void)
{
    t48_surface *s = t48_screen();
    const t48_theme *t = t48_theme_now();
    char line[200];
    t48_ui_clear(s, t->bg);
    t48_ui_header(s, "SIP accounts", t48_has_touch(), 0);
    for (int i = 0; i < 3; i++) {
        snprintf(line, sizeof line, "%d: %s %s", i, t48_account_aor(i), states[t48_account_state(i) % 5]);
        t48_text(s, 16, t48_ui_head_h() + 20 + i * 30, &t48_font_normal, t->text, line);
    }
    t48_damage_all();
}

static void headset(int slot, const char *user, const char *password)
{
    t48_account a = {.user = user, .domain = "pbx.example.org", .password = password,
                     .codecs = "G726-32/8000/1,PCMU/8000/1", .regint = 120,
                     .contact_params = slot == 0 ? "line=1;x-test=a" : NULL};
    t48_account_set(slot, &a);
}

int main(void)
{
    t48_event ev;
    long long talk_at = 0;   /* ms: when * asks to talk */

    if (t48_app_init() < 0) return 1;
    if (getenv(T48_ENV_APP_ID)) me = getenv(T48_ENV_APP_ID);
    fprintf(stderr, "%s: sip accounts offered: %s\n", me, t48_sip_ok() ? "yes" : "no");
    headset(0, "hs1", "Secret-one");
    headset(1, "hs2", "Secret-two");
    headset(2, "bad;user", "x");
    draw();
    for (;;) {
        long long now = t48_now_ms();
        if (talk_at && now >= talk_at) {
            talk_at = 0;
            t48_mcast_talk(1);
        }
        if (t48_poll(&ev, talk_at ? (int)(talk_at - now) : -1) < 0) break;
        if (ev.type == T48_EV_QUIT) break;
        if (ev.type == T48_EV_PAUSE) t48_paused();
        if (ev.type == T48_EV_RESUME || ev.type == T48_EV_THEME) draw();
        if (ev.type == T48_EV_ACCOUNT) {
            fprintf(stderr, "%s: account %d %s%s%s%s%s\n", me, ev.id, states[ev.state % 5], t48_account_aor(ev.id)[0] ? " " : "", t48_account_aor(ev.id),
                    t48_account_why(ev.id)[0] ? " because " : "", t48_account_why(ev.id));
            draw();
        }
        if (ev.type == T48_EV_SIP_NOTIFY) {
            const t48_notify *n = t48_sip_notify(&ev);
            char body[300];
            fprintf(stderr, "%s: notify to %d, event %s, type %s, %zu bytes: %s\n", me, n->slot, n->event,
                    n->content_type, n->len, n->body);
            snprintf(body, sizeof body, "<status>got %s</status>", n->event);
            int tok = t48_sip_request(n->slot, "NOTIFY", "sip:server@pbx.example.org",
                                      "Event: test-status\r\nContent-Type: application/test+xml\r\n", body);
            fprintf(stderr, "%s: sent status, token %d\n", me, tok);
        }
        if (ev.type == T48_EV_APPCALL)
            fprintf(stderr, "%s: call %s from %d, %s, %d %s\n", me, calls[ev.state % 4], ev.id, t48_appcall_peer(),
                    t48_appcall_code(), t48_appcall_reason());
        if (ev.type == T48_EV_MCAST)
            fprintf(stderr, "%s: multicast %s%s%s%s%s\n", me, groups[ev.state % 4], ev.id ? ", receiving from " : "",
                    ev.id ? t48_mcast_from() : "", t48_mcast_reason()[0] ? " because " : "", t48_mcast_reason());
        if (ev.type == T48_EV_SIP_RESPONSE)
            fprintf(stderr, "%s: answer to %d: %d %s\n", me, ev.id, ev.state, t48_sip_reason(&ev));
        if (ev.type != T48_EV_KEY || !ev.state) continue;
        if (ev.key == T48_KEY_BACK) break;
        if (ev.key == '1') t48_account_set(1, NULL);
        if (ev.key == '2') headset(1, "hs2", "wrong");
        if (ev.key == '4') t48_dial_headers(0, "800", "Call-Info: x=1\r\nX-Test: two words\r\n");
        if (ev.key == T48_KEY_HASH) t48_dial_headers(0, "800", "Call-Info x=1\r\n");   /* no colon */
        if (ev.key == '5') t48_dtmf('D');
        if (ev.key == '6') t48_hangup();
        if (ev.key == '7') t48_mcast_join("239.1.2.3:5004", "G726-32", 115);
        if (ev.key == '8') t48_mcast_talk(t48_mcast_state() != T48_MCAST_TALKING);
        if (ev.key == '9') t48_mcast_leave();
        if (ev.key == '0') t48_mcast_join("224.0.0.5:5004", "PCMU", -1);
        if (ev.key == '*') talk_at = t48_now_ms() + 1500;
        if (ev.key == '3') fprintf(stderr, "%s: sent from nowhere, token %d\n", me, t48_sip_request(5, "MESSAGE", "sip:server@pbx.example.org", NULL, "hi"));
    }
    return 0;
}
