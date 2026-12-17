// SPDX-License-Identifier: AGPL-3.0-or-later
/* t48-shell: the running app's own SIP accounts (API level 11, the
 * "sip" permission; docs/app-protocol.md#sip-accounts).
 *
 * baresip keeps them (the t48sipmsg module, docs/sip.md#an-apps-accounts),
 * marked as the app's, and its events for them say so ("app"); this file
 * takes those events before the phone sees them, so an app's account never
 * rings the phone or shows in its screens. It turns the app's ACCOUNT into
 * an accounts line, sends on the NOTIFYs that reach them as SIP_NOTIFY, and
 * the app's SIP_REQUEST as t48sipmsg's sipreq.
 *
 * The accounts live as long as the app: all of them go when it ends, which
 * unregisters them. When the shell connects to baresip, every app's account
 * still there from before is removed, and the running app's are added again
 * (baresip may have started again without them).
 *
 * The app may make one call at a time from its accounts, while it is in
 * front (docs/app-protocol.md#calls). It never reaches the phone's screens
 * or its call list; phone.c only puts its sound where it should be and
 * lights the lamps. It ends when the app leaves the front or ends. A call
 * to an app's account is turned away busy: apps do not answer calls.
 *
 * baresip runs only while there is an account: the phone's own, or an
 * app's. While an app holds one, a file says so (opt.app_accounts,
 * /run/t48-app-accounts), and the sip service starts baresip for it with
 * no account of the phone's (t48-sip). */
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "shell.h"

#define PENDING 16   /* requests waiting for their answer */

static struct slot {
    int used;
    char aor[140];        /* "sip:user@domain", as baresip names it */
    char line[700];       /* the accounts line, to add again after baresip starts again; it holds the password */
    int state;            /* T48_ACCOUNT_* last told */
} S[T48_APP_ACCOUNTS];

static char owner[64];    /* the app whose accounts these are, "" for none */

/* the app's call */
static struct {
    int state;            /* T48_APPCALL_* */
    int slot;
    int dialling;         /* our "dial" waits for its answer */
    char id[160];         /* baresip's, "" until the first event of it */
    char peer[128];
} C;

/* sipacct_add commands waiting for their answer, oldest first: the slot each was for */
static int adds[T48_APP_ACCOUNTS * 2], nadds;

/* requests sent, by our token ("a<seq>"), and the app's token for each */
static struct { unsigned seq; uint32_t token; int used; } req[PENDING];
static unsigned req_seq;
/* sipreq commands waiting for their answer, oldest first: the seq of each */
static unsigned reqs_q[PENDING];
static int nreqs_q;

/* The file kept while the app holds an account, so that SIP runs for it on
 * a phone with no account of its own. Holds the app's id. */
static void mark(void)
{
    static int was = -1;   /* -1: not known, at start: a file left from before goes */
    int any = 0;
    for (int i = 0; i < T48_APP_ACCOUNTS; i++) any |= S[i].used;
    if (any == was || !opt.app_accounts) return;
    was = any;
    if (any) {
        FILE *f = fopen(opt.app_accounts, "w");
        if (f) {
            fprintf(f, "%s\n", owner);
            fclose(f);
        } else {
            logmsg("app %s: %s: %s", owner, opt.app_accounts, strerror(errno));
        }
    } else if (unlink(opt.app_accounts) < 0 && errno != ENOENT) {
        logmsg("%s: %s", opt.app_accounts, strerror(errno));
    }
}

void appsip_init(void) { mark(); }

static void tell(int slot, int state, const char *why)
{
    struct t48_msg_account_state m;
    memset(&m, 0, sizeof m);
    m.slot = (uint8_t)slot;
    m.state = (uint8_t)state;
    snprintf(m.aor, sizeof m.aor, "%s", slot >= 0 && slot < T48_APP_ACCOUNTS ? S[slot].aor : "");
    snprintf(m.why, sizeof m.why, "%s", why ? why : "");
    if (slot >= 0 && slot < T48_APP_ACCOUNTS) S[slot].state = state;
    app_send(T48_MSG_ACCOUNT_STATE, &m, sizeof m);
}

static void respond(uint32_t token, int code, const char *reason)
{
    struct t48_msg_sip_response m;
    memset(&m, 0, sizeof m);
    m.token = token;
    m.code = (uint16_t)code;
    snprintf(m.reason, sizeof m.reason, "%s", reason ? reason : "");
    app_send(T48_MSG_SIP_RESPONSE, &m, sizeof m);
}

/* a value for baresip's accounts line, which has no quoting: no ; < > " or
 * spaces, nothing unprintable; and never the mark t48sipmsg puts on an app's
 * accounts. extra: more characters not allowed. */
static int value_ok(const char *v, const char *extra)
{
    for (const unsigned char *p = (const unsigned char *)v; *p; p++)
        if (*p <= ' ' || *p >= 127 || strchr(";<>\"", *p) || (extra && strchr(extra, *p))) return 0;
    return !strstr(v, "t48app");
}

/* where a request goes: a SIP URI, which may have parameters, with nothing unprintable and no spaces */
static int uri_ok(const char *u)
{
    if (strncasecmp(u, "sip:", 4) && strncasecmp(u, "sips:", 5)) return 0;
    for (const unsigned char *p = (const unsigned char *)u; *p; p++)
        if (*p <= ' ' || *p >= 127 || strchr("<>\"", *p)) return 0;
    return 1;
}

static int slot_of_aor(const char *aor)
{
    for (int i = 0; i < T48_APP_ACCOUNTS; i++)
        if (S[i].used && !strcasecmp(S[i].aor, aor)) return i;
    return -1;
}

/* sipacct_add, quiet about the password */
static void add(int i)
{
    char cmd[800], shown[200];
    if (nadds >= (int)(sizeof adds / sizeof adds[0])) return;
    snprintf(cmd, sizeof cmd, "%s %s", owner, S[i].line);
    snprintf(shown, sizeof shown, "%s %s", owner, S[i].aor);
    adds[nadds++] = i;
    sipc_cmd_log(NULL, "sipacct_add", cmd, shown);
    tell(i, T48_ACCOUNT_REGISTERING, NULL);
}

static void del(int i)
{
    sipc_cmd("sipacct_del", S[i].aor);
    S[i].used = 0;
    S[i].line[0] = 0;
}

/* Copy a fixed-size string from the app: zero-terminated within n, or "" */
static void take(char *out, const char *in, size_t n)
{
    memcpy(out, in, n);
    out[n - 1] = 0;
}

/* ACCOUNT, from an app that may have accounts */
void appsip_account(const struct t48_msg_account *a)
{
    struct t48_msg_account m = *a;
    int i = m.slot;
    char scheme[8] = "sip", *proxy;
    static const char *const transports[] = {"udp", "tcp", "tls"};

    if (i >= T48_APP_ACCOUNTS) return;
    if (!owner[0]) snprintf(owner, sizeof owner, "%s", app_id());
    if (S[i].used) del(i);
    if (!m.on) {
        logmsg("app %s: account %d removed", owner, i);
        tell(i, T48_ACCOUNT_OFF, NULL);
        S[i].aor[0] = 0;
        mark();
        return;
    }
    take(m.user, a->user, sizeof m.user);
    take(m.domain, a->domain, sizeof m.domain);
    take(m.auth_user, a->auth_user, sizeof m.auth_user);
    take(m.password, a->password, sizeof m.password);
    take(m.proxy, a->proxy, sizeof m.proxy);
    take(m.codecs, a->codecs, sizeof m.codecs);
    take(m.contact_params, a->contact_params, sizeof m.contact_params);
    snprintf(S[i].aor, sizeof S[i].aor, "sip:%s@%s", m.user, m.domain);

    const char *why = NULL;
    proxy = m.proxy;
    if (!strncasecmp(proxy, "sips:", 5)) { strcpy(scheme, "sips"); proxy += 5; }
    else if (!strncasecmp(proxy, "sip:", 4)) proxy += 4;
    if (!m.user[0] || !value_ok(m.user, "@:/?")) why = "Bad user";
    else if (!m.domain[0] || !value_ok(m.domain, "@/?") || !sip_host_ok(m.domain, 0)) why = "Bad domain";
    else if (!value_ok(m.auth_user, NULL)) why = "Bad authentication user";
    else if (!value_ok(m.password, NULL)) why = "Bad password";
    else if (!value_ok(proxy, "@/?") || !sip_host_ok(proxy, 0)) why = "Bad proxy";
    else if (strspn(m.codecs, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789/,.-") != strlen(m.codecs))
        why = "Bad codecs";
    /* URI parameters, semicolons between: unreserved characters, % escapes and = */
    else if (strspn(m.contact_params, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.!~*'%=;") !=
                 strlen(m.contact_params) ||
             (m.contact_params[0] && (m.contact_params[0] == ';' || strstr(m.contact_params, ";;") ||
                                      m.contact_params[strlen(m.contact_params) - 1] == ';')))
        why = "Bad contact parameters";
    else if (m.transport > T48_TRANSPORT_TLS) why = "Bad transport";
    else if (m.regint && (m.regint < 60 || m.regint > 86400)) why = "Bad registration interval";
    else if (slot_of_aor(S[i].aor) >= 0) why = "Already an account";
    if (why) {
        logmsg("app %s: account %d (%s) refused: %s", owner, i, S[i].aor, why);
        tell(i, T48_ACCOUNT_REFUSED, why);
        S[i].aor[0] = 0;
        mark();
        return;
    }

    const char *t = transports[m.transport];
    int k = snprintf(S[i].line, sizeof S[i].line, "<sip:%s@%s;transport=%s>", m.user, m.domain, t);
    if (m.auth_user[0]) k += snprintf(S[i].line + k, sizeof S[i].line - (size_t)k, ";auth_user=%s", m.auth_user);
    if (m.password[0]) k += snprintf(S[i].line + k, sizeof S[i].line - (size_t)k, ";auth_pass=%s", m.password);
    if (proxy[0]) k += snprintf(S[i].line + k, sizeof S[i].line - (size_t)k, ";outbound=\"%s:%s;transport=%s\"", scheme, proxy, t);
    k += snprintf(S[i].line + k, sizeof S[i].line - (size_t)k, ";regint=%u;answermode=manual;mwi=no;dtmfmode=rtpevent",
                  m.regint ? (unsigned)m.regint : 600u);
    /* none named: the phone's usual, as t48-sip offers for its own accounts; G.726 and BroadVoice only when named */
    k += snprintf(S[i].line + k, sizeof S[i].line - (size_t)k, ";audio_codecs=%s",
                  m.codecs[0] ? m.codecs : "opus/16000/1,G722/16000/1,PCMU/8000/1,PCMA/8000/1");
    if (m.contact_params[0]) {
        /* commas between them in the line (sip/patches/baresip-0005), which has semicolons of its own */
        char *c = S[i].line + k;
        snprintf(c, sizeof S[i].line - (size_t)k, ";contact_params=%s", m.contact_params);
        for (c += 16; *c; c++)
            if (*c == ';') *c = ',';
    }
    S[i].used = 1;
    logmsg("app %s: account %d is %s", owner, i, S[i].aor);
    mark();
    /* with baresip not there yet, or starting again, it waits and is added when it is */
    if (sipc_connected()) add(i);
    else tell(i, T48_ACCOUNT_FAILED, "No service");
}

/* SIP_REQUEST, from an app that may have accounts */
void appsip_request(const struct t48_msg_sip_request *r, const char *headers, const char *body)
{
    static const char *const methods[] = {"NOTIFY", "MESSAGE", "INFO", "OPTIONS", "PUBLISH"};
    char method[sizeof r->method], uri[sizeof r->uri], shown[300];
    int known = 0, p;

    take(method, r->method, sizeof method);
    take(uri, r->uri, sizeof uri);
    for (unsigned j = 0; j < sizeof methods / sizeof methods[0]; j++) known |= !strcmp(method, methods[j]);
    const char *why = NULL;
    if (r->slot >= T48_APP_ACCOUNTS || !S[r->slot].used) why = "No such account";
    else if (!known) why = "Method not allowed";
    else if (!uri_ok(uri)) why = "Bad URI";
    else if ((size_t)r->headers_len + r->body_len > T48_SIP_REQUEST_MAX) why = "Too big";
    else if (!sipc_connected()) why = "No service";
    /* no empty line among the headers (it would start the body), and nothing unprintable but line ends */
    for (int j = 0; !why && j < r->headers_len; j++) {
        unsigned char c = (unsigned char)headers[j];
        if ((c < ' ' && c != '\r' && c != '\n' && c != '\t') || c == 127) why = "Bad headers";
        else if (c == '\n' && (j == 0 || (j + 1 < r->headers_len && (headers[j + 1] == '\n' || headers[j + 1] == '\r'))))
            why = "Bad headers";
    }
    for (p = 0; !why && p < PENDING && req[p].used; p++) {}
    if (!why && p == PENDING) why = "Too many requests waiting";
    if (why) {
        logmsg("app %s: %s request not sent: %s", owner, method, why);
        respond(r->token, 0, why);
        return;
    }

    size_t n = 64 + strlen(S[r->slot].aor) + strlen(method) + strlen(uri) + r->headers_len + r->body_len + 8;
    char *cmd = malloc(n);
    if (!cmd) { respond(r->token, 0, "Out of memory"); return; }
    req[p].used = 1;
    req[p].seq = ++req_seq;
    req[p].token = r->token;
    int k = snprintf(cmd, n, "a%u %s %s %s\n", req[p].seq, S[r->slot].aor, method, uri);
    memcpy(cmd + k, headers, r->headers_len);
    k += r->headers_len;
    if (r->headers_len && headers[r->headers_len - 1] != '\n') cmd[k++] = '\n';
    cmd[k++] = '\n';
    memcpy(cmd + k, body, r->body_len);
    cmd[k + r->body_len] = 0;
    snprintf(shown, sizeof shown, "a%u %s %s %s, %u bytes", req[p].seq, S[r->slot].aor, method, uri,
             (unsigned)(r->headers_len + r->body_len));
    if (nreqs_q < PENDING) reqs_q[nreqs_q++] = req[p].seq;
    sipc_cmd_log(NULL, "sipreq", cmd, shown);
    free(cmd);
}

/* "a12": the request with that seq, or -1 */
static int req_by_token(const char *t)
{
    if (t[0] != 'a') return -1;
    unsigned seq = (unsigned)strtoul(t + 1, NULL, 10);
    for (int p = 0; p < PENDING; p++)
        if (req[p].used && req[p].seq == seq) return p;
    return -1;
}

/* the next comma-separated field of s into out; s moves past it */
static void field(const char **s, char *out, size_t n)
{
    size_t k = strcspn(*s, ",");
    snprintf(out, n, "%.*s", (int)k, *s);
    *s += k + ((*s)[k] == ',');
}

/* t48sipmsg's MODULE events: "t48sipmsg,notify,AOR,EVENT,TYPE,BODY", "t48sipmsg,response,TOKEN,CODE,REASON",
 * "t48sipmsg,toolarge,AOR,EVENT" */
static void module(const char *param)
{
    const char *s = param + strlen("t48sipmsg,");
    char what[16], aor[160], ev[128], ctype[128];
    field(&s, what, sizeof what);
    if (!strcmp(what, "response")) {
        char tok[40], code[8];
        field(&s, tok, sizeof tok);
        field(&s, code, sizeof code);
        int p = req_by_token(tok);
        if (p < 0) return;
        req[p].used = 0;
        respond(req[p].token, atoi(code), s);
        return;
    }
    field(&s, aor, sizeof aor);
    int i = slot_of_aor(aor);
    if (i < 0) return;
    field(&s, ev, sizeof ev);
    if (!strcmp(what, "toolarge")) {
        logmsg("app %s: a NOTIFY (%s) to account %d was too big to pass on", owner, ev, i);
        return;
    }
    if (strcmp(what, "notify")) return;
    field(&s, ctype, sizeof ctype);
    size_t len = strlen(s);
    if (len > T48_SIP_NOTIFY_MAX) len = T48_SIP_NOTIFY_MAX;
    unsigned char b[sizeof(struct t48_msg_sip_notify) + T48_SIP_NOTIFY_MAX];
    struct t48_msg_sip_notify m;
    memset(&m, 0, sizeof m);
    m.slot = (uint8_t)i;
    m.body_len = (uint16_t)len;
    snprintf(m.event, sizeof m.event, "%s", ev);
    snprintf(m.content_type, sizeof m.content_type, "%s", ctype);
    memcpy(b, &m, sizeof m);
    memcpy(b + sizeof m, s, len);
    logmsg("app %s: NOTIFY %s to account %d, %zu bytes", owner, ev, i, len);
    app_send(T48_MSG_SIP_NOTIFY, b, sizeof m + len);
}

/* ---------- the app's call ---------- */

static void call_tell(int code, const char *reason)
{
    struct t48_msg_call_state m;
    memset(&m, 0, sizeof m);
    m.state = (uint8_t)C.state;
    m.slot = (uint8_t)C.slot;
    m.code = (uint16_t)code;
    snprintf(m.peer, sizeof m.peer, "%s", C.peer);
    snprintf(m.reason, sizeof m.reason, "%s", reason ? reason : "");
    app_send(T48_MSG_CALL_STATE, &m, sizeof m);
}

/* refused before it was made: the app is told, nothing changes */
static void call_refuse(int slot, const char *uri, const char *why)
{
    struct t48_msg_call_state m;
    memset(&m, 0, sizeof m);
    m.state = T48_APPCALL_IDLE;
    m.slot = (uint8_t)slot;
    snprintf(m.peer, sizeof m.peer, "%s", uri);
    snprintf(m.reason, sizeof m.reason, "%s", why);
    logmsg("app %s: call to %s not made: %s", app_id(), uri, why);
    app_send(T48_MSG_CALL_STATE, &m, sizeof m);
}

/* it has ended (or never got going): the sound goes back, the app is told */
static void call_over(int code, const char *reason)
{
    if (C.state == T48_APPCALL_IDLE && !C.dialling) return;
    logmsg("app %s: call ended%s%s", owner, reason && reason[0] ? ": " : "", reason ? reason : "");
    C.state = T48_APPCALL_IDLE;
    C.id[0] = 0;
    phone_app_call_route(-1);
    call_tell(code, reason);
}

int appsip_in_call(void) { return C.state != T48_APPCALL_IDLE; }

/* where its sound goes: the app's own choice if it has the phone keys, else the handset when lifted,
 * else the loudspeaker. Again whenever that may have changed. */
void appsip_route(void)
{
    if (C.state != T48_APPCALL_IDLE) phone_app_call_route(app_call_route());
}

/* An app's header lines for its INVITE, made into ours: "Name: value", each ending LF; NULL if they will not do */
static const char *dial_headers(const char *h, size_t n, char *out, size_t size)
{
    size_t k = 0;
    int lines = 0;

    if (n > T48_DIAL_HEADERS_MAX) return NULL;
    for (size_t j = 0; j < n;) {
        const char *e = memchr(h + j, '\n', n - j);
        size_t l = e ? (size_t)(e - (h + j)) : n - j, next = j + l + 1;
        if (l && h[j + l - 1] == '\r') l--;
        if (!l) return NULL;                                   /* an empty line */
        const char *colon = memchr(h + j, ':', l);
        if (!colon || colon == h + j || ++lines > 8) return NULL;
        for (const char *c = h + j; c < h + j + l; c++)
            if ((unsigned char)*c < ' ' || (unsigned char)*c >= 127) return NULL;
        for (const char *c = h + j; c < colon; c++)
            if (!isalnum((unsigned char)*c) && !strchr("-_.!%*+`'~", *c)) return NULL;   /* a token */
        if (k + l + 2 > size) return NULL;
        memcpy(out + k, h + j, l);
        k += l;
        out[k++] = '\n';
        j = next;
    }
    out[k] = 0;
    return out;
}

void appsip_dial(const struct t48_msg_dial *d, const char *headers)
{
    char uri[sizeof d->uri], hdrs[T48_DIAL_HEADERS_MAX + 16], cmd[sizeof S[0].aor + sizeof uri + sizeof hdrs + 4];
    char shown[sizeof S[0].aor + sizeof uri + 32];
    int i = d->slot;

    take(uri, d->uri, sizeof uri);
    const char *why = NULL;
    if (i >= T48_APP_ACCOUNTS || !S[i].used) why = "No such account";
    else if (!uri[0] || !value_ok(uri, NULL)) why = "Bad number";
    else if (!dial_headers(headers, d->headers_len, hdrs, sizeof hdrs)) why = "Bad headers";
    else if (app_state() != APP_RUNNING) why = "Not in front";
    else if (C.state != T48_APPCALL_IDLE) why = "Already in a call";
    else if (phone_busy()) why = "Busy";
    else if (!sipc_connected()) why = "No service";
    if (why) { call_refuse(i, uri, why); return; }

    memset(&C, 0, sizeof C);
    C.slot = i;
    C.state = T48_APPCALL_CALLING;
    C.dialling = 1;
    snprintf(C.peer, sizeof C.peer, "%s", uri);
    logmsg("app %s: calling %s from account %d", owner, uri, i);
    /* t48sipmsg's: the INVITE carries the app's headers, if any */
    snprintf(cmd, sizeof cmd, "%s %s\n%s", S[i].aor, uri, hdrs);
    int lines = 0;
    for (const char *c = hdrs; *c; c++) lines += *c == '\n';
    if (lines) snprintf(shown, sizeof shown, "%s %s, %d header line%s", S[i].aor, uri, lines, lines > 1 ? "s" : "");
    else snprintf(shown, sizeof shown, "%s %s", S[i].aor, uri);
    sipc_cmd_log(NULL, "sipdial", cmd, shown);
    phone_app_call_route(app_call_route());
    call_tell(0, NULL);
}

void appsip_hangup(const char *why)
{
    if (C.state == T48_APPCALL_IDLE) return;
    if (C.id[0]) sipc_cmd("hangup", C.id);
    else sipc_cmd_from(S[C.slot].aor, "hangup", NULL);   /* baresip has not named it yet: the account's call */
    call_over(0, why);
}

void appsip_dtmf(int key)
{
    char d[2] = {(char)toupper(key), 0};
    if (C.state != T48_APPCALL_UP || !strchr("0123456789*#ABCD", d[0]) || !d[0]) return;
    sipc_cmd_from(S[C.slot].aor, "sndcode", d);
    audioc_key(d[0] >= 'A' && d[0] <= 'D' ? '#' : d[0]);   /* the owner hears a key tone, as in a call of the phone's */
}

/* "486 Busy Here": its status, and the rest */
static int status_of(const char *param, const char **rest)
{
    int code = 0;
    const char *p = param;
    while (*p >= '0' && *p <= '9' && p - param < 3) code = code * 10 + (*p++ - '0');
    if (p - param != 3 || (*p && *p != ' ')) { *rest = param; return 0; }
    *rest = *p ? p + 1 : p;
    return code;
}

static void call_event(int slot, const char *type, const char *j, const char *e)
{
    char id[160] = "", dir[12] = "", param[200] = "", peer[160] = "";
    t48_json_str(t48_json_get(j, e, "id"), e, id, sizeof id);
    t48_json_str(t48_json_get(j, e, "direction"), e, dir, sizeof dir);
    t48_json_str(t48_json_get(j, e, "param"), e, param, sizeof param);
    t48_json_str(t48_json_get(j, e, "peeruri"), e, peer, sizeof peer);
    int ours = C.state != T48_APPCALL_IDLE && slot == C.slot &&
               (C.id[0] ? !strcmp(id, C.id) : !strcmp(dir, "outgoing") && strcmp(type, "CLOSED"));
    if (!ours) {
        /* anything else on its accounts (a call already over, one baresip made by itself): ended */
        if (strcmp(type, "CLOSED") && id[0]) sipc_cmd("hangup", id);
        return;
    }
    if (!C.id[0]) snprintf(C.id, sizeof C.id, "%s", id);
    if (peer[0]) snprintf(C.peer, sizeof C.peer, "%s", peer);
    if (!strcmp(type, "RINGING") || !strcmp(type, "PROGRESS")) {
        if (C.state == T48_APPCALL_CALLING) { C.state = T48_APPCALL_RINGING; call_tell(0, NULL); }
    } else if (!strcmp(type, "ESTABLISHED")) {
        if (C.state != T48_APPCALL_UP) {
            logmsg("app %s: call up", owner);
            C.state = T48_APPCALL_UP;
            call_tell(0, NULL);
        }
    } else if (!strcmp(type, "CLOSED")) {
        const char *rest;
        int code = status_of(param, &rest);
        C.dialling = 0;
        call_over(code, rest);
    }
}

int appsip_event(const char *type, const char *j, const char *e)
{
    char app[72] = "", aor[160] = "";
    const char *pv = t48_json_get(j, e, "param");
    int mine;

    /* a request's answer has no account, and so no app: its param says whose */
    if (!strcmp(type, "MODULE") && pv) {
        char head[24] = "";
        t48_json_str(pv, e, head, sizeof head);
        if (!strncmp(head, "t48sipmsg,", 10)) {
            size_t n = (size_t)(e - pv) + 1;
            char *param = malloc(n);
            if (param && t48_json_str(pv, e, param, n) && owner[0]) module(param);
            free(param);
            return 1;
        }
    }
    if (!t48_json_str(t48_json_get(j, e, "app"), e, app, sizeof app)) return 0;
    mine = owner[0] && !strcmp(app, owner);
    t48_json_str(t48_json_get(j, e, "accountaor"), e, aor, sizeof aor);

    if (!strcmp(type, "CALL_INCOMING")) {
        char id[160] = "", arg[200];
        t48_json_str(t48_json_get(j, e, "id"), e, id, sizeof id);
        logmsg("app %s: a call to %s turned away: apps take no calls", app, aor);
        snprintf(arg, sizeof arg, "%s scode=486", id);
        if (id[0]) sipc_cmd("hangup", arg);
        return 1;
    }
    int i = mine ? slot_of_aor(aor) : -1;
    if (i < 0) return 1;
    if (!strncmp(type, "CALL_", 5)) { call_event(i, type + 5, j, e); return 1; }
    char param[80] = "";
    t48_json_str(pv, e, param, sizeof param);
    if (!strcmp(type, "REGISTER_OK") && S[i].state != T48_ACCOUNT_REGISTERED) {
        logmsg("app %s: account %d registered", owner, i);
        tell(i, T48_ACCOUNT_REGISTERED, NULL);
    } else if (!strcmp(type, "REGISTER_FAIL")) {
        logmsg("app %s: account %d registration failed: %s", owner, i, param);
        tell(i, T48_ACCOUNT_FAILED, param);
    } else if (!strcmp(type, "REGISTERING") && S[i].state != T48_ACCOUNT_REGISTERING &&
               S[i].state != T48_ACCOUNT_REGISTERED) {
        tell(i, T48_ACCOUNT_REGISTERING, NULL);
    }
    return 1;
}

int appsip_response(const char *token, int ok, const char *data)
{
    if (!strcmp(token, "sipdial") && C.dialling) {
        C.dialling = 0;
        if (!ok) call_over(0, data[0] ? data : "Call failed");
        return 1;
    }
    if (!strcmp(token, "sipacct_add")) {
        int i = nadds ? adds[0] : -1;
        if (nadds) memmove(adds, adds + 1, (size_t)--nadds * sizeof adds[0]);
        if (!ok && i >= 0 && S[i].used) {
            logmsg("app %s: account %d refused: %.80s", owner, i, data);
            S[i].used = 0;
            S[i].line[0] = 0;
            tell(i, T48_ACCOUNT_REFUSED, data);
            S[i].aor[0] = 0;
        }
        return 1;
    }
    if (!strcmp(token, "sipreq")) {
        unsigned seq = nreqs_q ? reqs_q[0] : 0;
        if (nreqs_q) memmove(reqs_q, reqs_q + 1, (size_t)--nreqs_q * sizeof reqs_q[0]);
        if (!ok) {
            char t[16];
            snprintf(t, sizeof t, "a%u", seq);
            int p = req_by_token(t);
            if (p >= 0) {
                req[p].used = 0;
                respond(req[p].token, 0, data);
            }
        }
        return 1;
    }
    return !strcmp(token, "sipacct_del") || !strcmp(token, "sipacct_clear");
}

void appsip_link(int up)
{
    nadds = nreqs_q = 0;
    for (int p = 0; p < PENDING; p++)
        if (req[p].used) { req[p].used = 0; respond(req[p].token, 0, "No service"); }
    if (!up) {
        C.dialling = 0;
        call_over(0, "No service");
        for (int i = 0; i < T48_APP_ACCOUNTS; i++)
            if (S[i].used) tell(i, T48_ACCOUNT_FAILED, "No service");
        return;
    }
    /* anything left from before (a shell that stopped, an app that was killed with it), then ours again */
    sipc_cmd("sipacct_clear", NULL);
    for (int i = 0; i < T48_APP_ACCOUNTS; i++)
        if (S[i].used) add(i);
}

void appsip_gone(void)
{
    if (C.state != T48_APPCALL_IDLE && sipc_connected()) appsip_hangup("App closed");
    memset(&C, 0, sizeof C);
    phone_app_call_route(-1);
    /* owner is set by the app's first ACCOUNT: one that had none has nothing to clear */
    if (owner[0] && sipc_connected()) {
        sipc_cmd("sipacct_clear", owner);
        logmsg("app %s: its accounts removed", owner);
    }
    memset(S, 0, sizeof S);
    mark();
    memset(req, 0, sizeof req);
    nadds = nreqs_q = 0;
    owner[0] = 0;
}
