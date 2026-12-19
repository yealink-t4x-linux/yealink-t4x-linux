// SPDX-License-Identifier: AGPL-3.0-or-later
/* t48-shell: apps' agents (API level 12, docs/app-protocol.md#agents). An
 * agent is a second program in an app's folder, named by its manifest's
 * "agent", that runs while the app is closed: it watches for something and
 * sends notifications (notify.c). It runs only with the "background"
 * permission and the owner's leave (Settings, App settings: Run in the
 * background; the "agents" settings file), as the app's own user, niced, with
 * a memory cap, and is killed if it uses too much CPU. It is started again
 * after a crash, waiting longer each time, and again when the app's settings
 * change or the app is updated. It speaks a little of the app protocol over
 * its socket: HELLO (T48_HELLO_AGENT, no screen), SETTING, START, QUIT; and
 * READY, NOTIFY and NOTIFY_CANCEL from it. */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "shell.h"

#define SYNC_MS 2000                 /* how often the settings and the folders are looked at */
#define QUIT_MS 1000                 /* between QUIT and killing */
#define BACKOFF_MIN_MS 1000
#define BACKOFF_MAX_MS (5 * 60 * 1000)
#define STEADY_MS 60000              /* running this long resets the wait after a crash */
#define CPU_SAMPLE_MS 10000          /* its CPU time is looked at this often */
#define CPU_WINDOW 6                 /* samples: a minute */
#define CPU_MAX_PERCENT 20           /* more than this over the minute: killed */
#define AGENT_MEM (8L * 1024 * 1024) /* its address space; docs/app-protocol.md#agents */

enum ag_state { AG_OFF, AG_RUNNING, AG_QUITTING, AG_WAITING };
static const char *const ag_names[] = {"off", "running", "quitting", "waiting"};

static struct agent {
    char id[64];
    enum ag_state state;
    pid_t pid;
    int sock;
    long long started, deadline;     /* deadline: QUITTING's kill, or WAITING's start */
    long long backoff;
    char sig[64];                    /* what it was started with: its folder and settings file, to see a change */
    int restart;                     /* quit to start again at once (settings changed) */
    unsigned char rx[sizeof(struct t48_msg_hdr) + sizeof(struct t48_msg_notify) + 64];
    size_t rx_n;
    long long cpu[CPU_WINDOW];       /* clock ticks of CPU time, the last minute's samples */
    int ncpu;
    long long cpu_next;
    int api;
} ag[MAX_AGENTS];
static long long next_sync;

/* may this app's agent run now: it has one, the permission, and the owner's leave */
static int wanted(const struct manifest *m)
{
    return m && m->agent[0] && manifest_may(m, "background") && !strcmp(cfg_str("agents", m->id, "off"), "on");
}

/* the folder and the settings file as they are now: a change starts the agent again */
static void signature(const struct manifest *m, char *out, size_t n)
{
    struct stat d, c;
    char conf[400];
    snprintf(conf, sizeof conf, "%s/apps/%s.conf", opt.config, m->id);
    if (stat(m->dir, &d) < 0) memset(&d, 0, sizeof d);
    if (stat(conf, &c) < 0) memset(&c, 0, sizeof c);
    snprintf(out, n, "%lx:%lx:%lx:%lld", (unsigned long)d.st_dev, (unsigned long)d.st_ino, (unsigned long)c.st_ino,
             (long long)c.st_mtime * 1000 + (long long)(c.st_mtim.tv_nsec / 1000000));
}

static struct agent *slot_of(const char *id)
{
    for (int i = 0; i < MAX_AGENTS; i++)
        if (ag[i].state != AG_OFF && !strcmp(ag[i].id, id)) return &ag[i];
    return NULL;
}

static void send_to(struct agent *a, int type, const void *payload, size_t len)
{
    unsigned char b[sizeof(struct t48_msg_hdr) + 300];
    struct t48_msg_hdr h = {(uint16_t)type, (uint16_t)len};
    if (a->sock < 0 || len > sizeof b - sizeof h) return;
    memcpy(b, &h, sizeof h);
    if (len) memcpy(b + sizeof h, payload, len);
    ssize_t k = send(a->sock, b, sizeof h + len, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (k == (ssize_t)(sizeof h + len)) return;
    if (k >= 0 || errno == EAGAIN || errno == EWOULDBLOCK) {
        logmsg("agent %s is not reading its socket: killing it", a->id);
        kill(-a->pid, SIGKILL);
    }
}

static void start(struct agent *a, const struct manifest *m)
{
    int sv[2];
    char path[400], data[400], conf[400];
    snprintf(path, sizeof path, "%s/%s", m->dir, m->agent);
    if (access(path, X_OK) < 0) {
        logmsg("agent %s: program missing: %s", m->id, m->agent);
        a->state = AG_WAITING;
        a->deadline = t48_now_ms() + BACKOFF_MAX_MS;
        return;
    }
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) return;
    uid_t uid = manifest_uid(m->id);
    mkdir(opt.data, 0755);
    snprintf(data, sizeof data, "%s/%s", opt.data, m->id);
    mkdir(data, 0700);
    if (geteuid() == 0 && chown(data, uid, uid) < 0) logmsg("chown %s: %s", data, strerror(errno));
    char full[PATH_MAX];
    if (data[0] != '/' && realpath(data, full) && strlen(full) < sizeof data) strcpy(data, full);

    pid_t pid = fork();
    if (pid < 0) { close(sv[0]); close(sv[1]); return; }
    if (pid == 0) {
        setpgid(0, 0);
        int s = fcntl(sv[1], F_DUPFD, 10);
        dup2(s, 3);
        for (int fd = 4; fd < 256; fd++) close(fd);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) { dup2(nul, 0); if (nul) close(nul); }
        if (geteuid() == 0 && (setgroups(0, NULL) < 0 || setgid(uid) < 0 || setuid(uid) < 0)) _exit(126);
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (nice(10) < 0) {}
        /* the cap, but not round an emulator that runs it (the simulator's --runner, qemu) */
        struct rlimit rl = {AGENT_MEM, AGENT_MEM};
        if (!opt.runner) setrlimit(RLIMIT_AS, &rl);
        if (chdir(m->dir) < 0) _exit(126);
        setenv(T48_ENV_SOCKET, "3", 1);
        setenv(T48_ENV_AGENT, "1", 1);
        setenv(T48_ENV_APP_ID, m->id, 1);
        if (opt.tls && access(opt.tls, X_OK) == 0) setenv(T48_ENV_TLS, opt.tls, 1);
        else unsetenv(T48_ENV_TLS);
        setenv(T48_ENV_APP_DATA, data, 1);
        setenv("HOME", data, 1);
        unsetenv(T48_ENV_BUFFER);
        signal(SIGPIPE, SIG_DFL);
        if (opt.runner) execlp(opt.runner, opt.runner, path, (char *)NULL);
        execl(path, m->agent, (char *)NULL);
        _exit(127);
    }
    setpgid(pid, pid);
    close(sv[1]);
    snprintf(a->id, sizeof a->id, "%s", m->id);
    a->state = AG_RUNNING;
    a->pid = pid;
    a->sock = sv[0];
    a->rx_n = 0;
    a->started = t48_now_ms();
    a->restart = 0;
    a->ncpu = 0;
    a->cpu_next = a->started + CPU_SAMPLE_MS;
    a->api = 0;
    signature(m, a->sig, sizeof a->sig);
    logmsg("agent %s started, pid %d%s", m->id, (int)pid, geteuid() == 0 ? " as its own user" : "");

    struct t48_msg_hello hello = {T48_API_LEVEL, 0, 0, T48_FORMAT_XRGB8888, 0, 0, T48_HELLO_AGENT};
    send_to(a, T48_MSG_HELLO, &hello, sizeof hello);
    snprintf(conf, sizeof conf, "apps/%s", m->id);
    for (int i = 0; i < m->nsettings; i++) {
        char key[64], val[200], kv[280];
        size_t kl = strcspn(m->settings[i], "=");
        snprintf(key, sizeof key, "%.*s", (int)kl, m->settings[i]);
        if (cfg_get(conf, key, val, sizeof val)) snprintf(kv, sizeof kv, "%s=%s", key, val);
        else snprintf(kv, sizeof kv, "%s", m->settings[i]);
        send_to(a, T48_MSG_SETTING, kv, strlen(kv));
    }
    send_to(a, T48_MSG_START, NULL, 0);
}

static void ask_quit(struct agent *a, int restart)
{
    if (a->state != AG_RUNNING) return;
    send_to(a, T48_MSG_QUIT, NULL, 0);
    a->state = AG_QUITTING;
    a->restart = restart;
    a->deadline = t48_now_ms() + QUIT_MS;
}

/* Start, stop or restart agents to match what is installed and allowed now */
void agents_sync(void)
{
    long long now = t48_now_ms();
    next_sync = now + SYNC_MS;
    for (int i = 0; i < MAX_AGENTS; i++) {
        struct agent *a = &ag[i];
        if (a->state == AG_OFF) continue;
        const struct manifest *m = manifest_find(a->id);
        if (!wanted(m)) {
            if (a->state == AG_WAITING) a->state = AG_OFF;
            else if (a->state == AG_RUNNING) { logmsg("agent %s: no longer wanted", a->id); ask_quit(a, 0); }
            continue;
        }
        char sig[sizeof a->sig];
        signature(m, sig, sizeof sig);
        if (a->state == AG_RUNNING && strcmp(sig, a->sig)) {
            logmsg("agent %s: its app or settings changed: starting it again", a->id);
            ask_quit(a, 1);
        }
    }
    for (int i = 0; i < napps; i++) {
        const struct manifest *m = &apps[i];
        if (!wanted(m) || slot_of(m->id)) continue;
        struct agent *a = NULL;
        for (int k = 0; k < MAX_AGENTS && !a; k++) if (ag[k].state == AG_OFF) a = &ag[k];
        if (!a) { logmsg("agent %s: no room (%d agents run at most)", m->id, MAX_AGENTS); continue; }
        memset(a, 0, sizeof *a);
        a->sock = -1;
        a->backoff = BACKOFF_MIN_MS;
        start(a, m);
    }
}

void agents_stop_all(void)
{
    for (int i = 0; i < MAX_AGENTS; i++)
        if (ag[i].state == AG_RUNNING || ag[i].state == AG_QUITTING) kill(-ag[i].pid, SIGKILL);
}

int agents_fds(struct pollfd *p, int max, int *which)
{
    int n = 0;
    for (int i = 0; i < MAX_AGENTS && n < max; i++)
        if ((ag[i].state == AG_RUNNING || ag[i].state == AG_QUITTING) && ag[i].sock >= 0) {
            p[n].fd = ag[i].sock;
            p[n].events = POLLIN;
            which[n++] = i;
        }
    return n;
}

static void misbehaved(struct agent *a, const char *why)
{
    logmsg("agent %s %s: killing it", a->id, why);
    kill(-a->pid, SIGKILL);
}

void agents_readable(int i)
{
    struct agent *a = &ag[i];
    ssize_t k = recv(a->sock, a->rx + a->rx_n, sizeof a->rx - a->rx_n, MSG_DONTWAIT);
    if (k <= 0) {
        if (k == 0 || (errno != EAGAIN && errno != EINTR)) { close(a->sock); a->sock = -1; }
        return;
    }
    a->rx_n += (size_t)k;
    for (;;) {
        struct t48_msg_hdr h;
        if (a->rx_n < sizeof h) break;
        memcpy(&h, a->rx, sizeof h);
        if (h.len > sizeof a->rx - sizeof h) { misbehaved(a, "sent something too long"); a->rx_n = 0; return; }
        if (a->rx_n < sizeof h + h.len) break;
        const unsigned char *p = a->rx + sizeof h;
        if (h.type == T48_MSG_READY && h.len >= sizeof(struct t48_msg_ready)) {
            struct t48_msg_ready r;
            memcpy(&r, p, sizeof r);
            a->api = r.api;
            logmsg("agent %s ready (API level %d)", a->id, r.api);
        } else if (h.type == T48_MSG_NOTIFY && h.len >= sizeof(struct t48_msg_notify)) {
            struct t48_msg_notify m;
            memcpy(&m, p, sizeof m);
            notify_post(a->id, &m);
        } else if (h.type == T48_MSG_NOTIFY_CANCEL && h.len >= sizeof(struct t48_msg_notify_cancel)) {
            struct t48_msg_notify_cancel c;
            memcpy(&c, p, sizeof c);
            notify_cancel(a->id, c.id);
        }
        /* anything else: not for an agent, skipped */
        a->rx_n -= sizeof h + h.len;
        memmove(a->rx, a->rx + sizeof h + h.len, a->rx_n);
    }
}

/* clock ticks of CPU time it has used, from /proc; -1 if it cannot be read */
static long long cpu_ticks(pid_t pid)
{
    char path[64], b[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    char *p = strrchr(b, ')');   /* after the name, which may have spaces */
    unsigned long long ut, st;
    if (!p || sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) != 2) return -1;
    return (long long)(ut + st);
}

int agents_timeout(long long now)
{
    long long t = next_sync;
    for (int i = 0; i < MAX_AGENTS; i++) {
        if (ag[i].state == AG_QUITTING || ag[i].state == AG_WAITING) if (ag[i].deadline < t) t = ag[i].deadline;
        if (ag[i].state == AG_RUNNING && ag[i].cpu_next < t) t = ag[i].cpu_next;
    }
    return t > now ? (int)(t - now) : 0;
}

void agents_tick(long long now)
{
    for (int i = 0; i < MAX_AGENTS; i++) {
        struct agent *a = &ag[i];
        if (a->state == AG_QUITTING && now >= a->deadline) {
            logmsg("agent %s did not quit when asked: killing it", a->id);
            kill(-a->pid, SIGKILL);
            a->deadline = now + QUIT_MS;
        } else if (a->state == AG_WAITING && now >= a->deadline) {
            const struct manifest *m = manifest_find(a->id);
            if (wanted(m)) start(a, m);
            else a->state = AG_OFF;
        } else if (a->state == AG_RUNNING && now >= a->cpu_next) {
            a->cpu_next = now + CPU_SAMPLE_MS;
            long long t = cpu_ticks(a->pid);
            if (t < 0) continue;
            if (a->ncpu == CPU_WINDOW) { memmove(a->cpu, a->cpu + 1, (CPU_WINDOW - 1) * sizeof a->cpu[0]); a->ncpu--; }
            a->cpu[a->ncpu++] = t;
            long hz = sysconf(_SC_CLK_TCK);
            long long used = a->cpu[a->ncpu - 1] - a->cpu[0], span = (long long)(a->ncpu - 1) * CPU_SAMPLE_MS;
            if (a->ncpu == CPU_WINDOW && hz > 0 && used * 1000 * 100 > (long long)CPU_MAX_PERCENT * span * hz)
                misbehaved(a, "used too much CPU");
        }
    }
    if (now >= next_sync) agents_sync();
}

/* 1 if that child was an agent */
int agents_reaped(pid_t pid, int status)
{
    for (int i = 0; i < MAX_AGENTS; i++) {
        struct agent *a = &ag[i];
        if ((a->state != AG_RUNNING && a->state != AG_QUITTING) || a->pid != pid) continue;
        kill(-a->pid, SIGKILL);   /* anything it started goes with it */
        if (a->sock >= 0) close(a->sock);
        a->sock = -1;
        long long now = t48_now_ms();
        int asked = a->state == AG_QUITTING;
        if (asked && a->restart) {
            logmsg("agent %s stopped", a->id);
            const struct manifest *m = manifest_find(a->id);
            a->state = AG_OFF;
            if (wanted(m)) { a->backoff = BACKOFF_MIN_MS; start(a, m); }
            return 1;
        }
        if (asked) { logmsg("agent %s stopped", a->id); a->state = AG_OFF; return 1; }
        if (now - a->started >= STEADY_MS) a->backoff = BACKOFF_MIN_MS;
        char why[80];
        if (WIFSIGNALED(status)) snprintf(why, sizeof why, "crashed: %s", strsignal(WTERMSIG(status)));
        else snprintf(why, sizeof why, "exit status %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        logmsg("agent %s gone (%s): starting it again in %lld s", a->id, why, a->backoff / 1000);
        a->state = AG_WAITING;
        a->deadline = now + a->backoff;
        a->backoff = a->backoff * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : a->backoff * 2;
        return 1;
    }
    return 0;
}

/* for the simulator's checks: agent.ID is off, running, quitting or waiting */
const char *agents_state(const char *key)
{
    if (strncmp(key, "agent.", 6)) return NULL;
    struct agent *a = slot_of(key + 6);
    return a ? ag_names[a->state] : "off";
}
