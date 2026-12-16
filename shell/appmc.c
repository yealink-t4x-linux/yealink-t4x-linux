// SPDX-License-Identifier: AGPL-3.0-or-later
/* t48-shell: push to talk over multicast for the running app (API level 11,
 * the "multicast" permission; docs/app-protocol.md#multicast).
 *
 * baresip does the audio (the t48mcast module, docs/sip.md#multicast-audio);
 * this file keeps the app to the rules:
 *  - talking starts only just after the owner pressed a key or touched the
 *    screen in the app (it need not be held), and the Mute lamp is lit
 *    while it talks;
 *  - the app leaving the front stops talking and leaves the group, and
 *    coming back joins it again; the app ending leaves it for good;
 *  - 224.0.0.0/24, the local network's own groups, are refused;
 *  - while in the group, its sound is on the loudspeaker, or the handset
 *    while lifted (as the app's own call is), and lifting the handset does
 *    not open the phone's screen.
 * t48mcast's events become MCAST_STATE. */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "shell.h"

#define PRESS_MS 1000   /* how long after a press or a touch talking may start */

static struct {
    int want;             /* the app has joined a group (it may be left for now: off the screen) */
    char group[24], codec[32];
    int pt;               /* 255: the codec's own */
    int state;            /* T48_MCAST_* told */
    int receiving;
    char from[48];
    int joined;           /* t48mcast says it is in the group */
    int talking;
    int call_paused;      /* t48mcast is paused for a call */
} M;

static void tell(const char *reason)
{
    struct t48_msg_mcast_state m;
    memset(&m, 0, sizeof m);
    M.state = !M.want ? T48_MCAST_OFF : !M.joined || M.call_paused ? T48_MCAST_PAUSED
            : M.talking ? T48_MCAST_TALKING : T48_MCAST_LISTENING;
    m.state = (uint8_t)M.state;
    m.receiving = (uint8_t)(M.receiving && M.joined);
    snprintf(m.group, sizeof m.group, "%s", M.want ? M.group : "");
    snprintf(m.from, sizeof m.from, "%s", m.receiving ? M.from : "");
    snprintf(m.reason, sizeof m.reason, "%s", reason ? reason : "");
    app_send(T48_MSG_MCAST_STATE, &m, sizeof m);
}

/* the Mute lamp while it talks; and while it is in the group, not paused, the sound
 * routed as the app's call would be */
static void lamp(void)
{
    phone_app_talk(M.talking);
    phone_app_mcast(M.want && M.joined && !M.call_paused);
}

static void join_now(void)
{
    char arg[80];
    if (M.pt == 255) snprintf(arg, sizeof arg, "%s %s", M.group, M.codec);
    else snprintf(arg, sizeof arg, "%s %s %d", M.group, M.codec, M.pt);
    sipc_cmd("mcjoin", arg);
}

static void leave_now(void)
{
    if (M.talking) sipc_cmd("mctalk", "off");
    sipc_cmd("mcleave", NULL);
    M.joined = M.talking = M.receiving = 0;
    lamp();
}

/* "239.1.2.3:5004": a multicast group outside 224.0.0.0/24, and a port */
static int group_ok(const char *g)
{
    char a[24];
    struct in_addr in;
    const char *colon = strrchr(g, ':');
    if (!colon || colon == g || (size_t)(colon - g) >= sizeof a) return 0;
    snprintf(a, sizeof a, "%.*s", (int)(colon - g), g);
    if (inet_pton(AF_INET, a, &in) != 1) return 0;
    uint32_t ip = ntohl(in.s_addr);
    if ((ip >> 28) != 0xe || (ip >> 8) == 0xe00000) return 0;
    size_t n = strlen(colon + 1);
    if (!n || n > 5 || strspn(colon + 1, "0123456789") != n) return 0;
    long port = atol(colon + 1);
    return port >= 1 && port <= 65535;
}

void appmc_join(const struct t48_msg_mcast_join *j)
{
    char group[sizeof j->group], codec[sizeof j->codec];
    memcpy(group, j->group, sizeof group);
    group[sizeof group - 1] = 0;
    memcpy(codec, j->codec, sizeof codec);
    codec[sizeof codec - 1] = 0;
    const char *why = NULL;
    if (!group_ok(group)) why = "Bad group";
    else if (!codec[0] || strspn(codec, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-./") != strlen(codec))
        why = "Bad codec";
    else if (j->pt > 127 && j->pt != 255) why = "Bad payload type";
    else if (!sipc_connected()) why = "No service";
    if (why) {
        logmsg("app %s: multicast %s refused: %s", app_id(), group, why);
        tell(why);
        return;
    }
    if (M.want && M.joined) leave_now();
    M.want = 1;
    snprintf(M.group, sizeof M.group, "%s", group);
    snprintf(M.codec, sizeof M.codec, "%s", codec);
    M.pt = j->pt;
    M.joined = M.talking = M.receiving = M.call_paused = 0;
    logmsg("app %s: multicast %s, %s", app_id(), group, codec);
    if (app_state() == APP_RUNNING) join_now();   /* told when t48mcast has joined it */
    else tell(NULL);
}

void appmc_leave(void)
{
    if (!M.want) return;
    logmsg("app %s: multicast %s left", app_id(), M.group);
    if (M.joined) leave_now();
    M.want = 0;
    tell(NULL);
}

void appmc_talk(int on)
{
    if (!on) {
        if (M.talking) sipc_cmd("mctalk", "off");
        return;
    }
    const char *why = NULL;
    if (!M.want || !M.joined) why = "Not listening";
    else if (M.call_paused) why = "In a call";
    else if (app_state() != APP_RUNNING) why = "Not in front";
    else if (!app_pressed_within(PRESS_MS)) why = "No key pressed";
    if (why) {
        logmsg("app %s: talk refused: %s", app_id(), why);
        tell(why);
        return;
    }
    sipc_cmd("mctalk", "on");
}

/* the app came to the front, or left it */
void appmc_front(int front)
{
    if (!M.want) return;
    if (!front && M.joined) {
        logmsg("app %s: multicast left while it is off the screen", app_id());
        leave_now();
        tell(NULL);
    } else if (front && !M.joined && sipc_connected()) {
        join_now();
    }
}

int appmc_event(const char *type, const char *j, const char *e)
{
    char param[200] = "";
    if (strcmp(type, "MODULE")) return 0;
    t48_json_str(t48_json_get(j, e, "param"), e, param, sizeof param);
    if (strncmp(param, "t48mcast,", 9)) return 0;
    if (!M.want) return 1;   /* nobody's: a tool over SSH, say */
    const char *what = param + 9, *detail = strchr(what, ',');
    detail = detail ? detail + 1 : "";
    if (!strncmp(what, "joined,", 7)) {
        M.joined = 1;
        M.call_paused = 0;
    } else if (!strncmp(what, "left,", 5)) {
        M.joined = M.talking = M.receiving = 0;
    } else if (!strncmp(what, "talk,", 5)) {
        M.talking = !strcmp(detail, "on");
        logmsg("app %s: multicast talk %s", app_id(), M.talking ? "on" : "off");
    } else if (!strncmp(what, "rx,", 3)) {
        M.receiving = !strncmp(detail, "start", 5);
        const char *f = M.receiving ? strchr(detail + 6, ',') : NULL;
        snprintf(M.from, sizeof M.from, "%s", f ? f + 1 : "");
    } else if (!strncmp(what, "paused", 6)) {
        M.call_paused = 1;
        M.talking = M.receiving = 0;
    } else if (!strncmp(what, "resumed", 7)) {
        M.call_paused = 0;
    } else if (!strncmp(what, "error,", 6)) {
        const char *why = !strcmp(detail, "join") ? "Cannot join" : !strcmp(detail, "microphone") ? "No microphone"
                        : !strcmp(detail, "player") ? "No sound" : detail;
        logmsg("app %s: multicast: %s", app_id(), why);
        if (!strcmp(detail, "join")) M.want = M.joined = 0;
        M.talking = M.talking && strcmp(detail, "microphone");
        lamp();
        tell(why);
        return 1;
    } else {
        return 1;
    }
    lamp();
    tell(NULL);
    return 1;
}

int appmc_response(const char *token, int ok, const char *data)
{
    if (strcmp(token, "mcjoin") && strcmp(token, "mctalk") && strcmp(token, "mcleave")) return 0;
    if (!ok && M.want) {
        logmsg("app %s: %s refused: %.80s", app_id(), token, data);
        if (!strcmp(token, "mcjoin")) M.want = 0;   /* a group t48mcast will not take is not wanted */
        tell(data);
    }
    return 1;
}

void appmc_link(int up)
{
    M.joined = M.talking = M.receiving = M.call_paused = 0;
    lamp();
    if (!up) {
        if (M.want) tell("No service");
        return;
    }
    if (M.want && app_state() == APP_RUNNING) join_now();
}

void appmc_gone(void)
{
    if (M.want && M.joined && sipc_connected()) leave_now();
    memset(&M, 0, sizeof M);
    lamp();
}
