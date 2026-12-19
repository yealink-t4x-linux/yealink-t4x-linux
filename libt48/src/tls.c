// SPDX-License-Identifier: AGPL-3.0-or-later
/* libt48: TLS through the firmware's helper, t48-tls (docs/tls.md). The app
 * gets a plain socket; the helper, a child of the app, does the TLS. Its path
 * is in T48_TLS, which the shell sets for apps and agents. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "t48.h"

extern char **environ;

#define NHELPERS 16
static struct { int fd; pid_t pid; } helpers[NHELPERS];

int t48_tls_ok(void)
{
    const char *p = getenv(T48_ENV_TLS);
    return p && *p && access(p, X_OK) == 0;
}

static void reap(void)
{
    for (int i = 0; i < NHELPERS; i++)
        if (helpers[i].pid > 0 && waitpid(helpers[i].pid, NULL, WNOHANG) == helpers[i].pid) helpers[i].pid = 0;
}

/* the helper, to host:port, or on the connection tcp (>= 0) the caller made */
static int spawn(const char *host, const char *port, int tcp, const t48_tls_opts *o, t48_tls_info *info, char *err, size_t errn)
{
    const char *helper = getenv(T48_ENV_TLS);
    char timeout[16], sockn[8], statn[8], fdn[8] = "5";
    const char *argv[34];
    int n = 0, sv[2], st[2];
    t48_tls_opts none = {0};
    if (!o) o = &none;
    if (info) memset(info, 0, sizeof *info);
    reap();
    if (!t48_tls_ok()) { snprintf(err, errn, "No TLS on this phone (t48-tls)"); return -1; }
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) { snprintf(err, errn, "No socket"); return -1; }
    if (pipe2(st, O_CLOEXEC) < 0) { close(sv[0]); close(sv[1]); snprintf(err, errn, "No pipe"); return -1; }
    /* the helper's: the plain socket on 3, the status on 4 */
    snprintf(sockn, sizeof sockn, "3");
    snprintf(statn, sizeof statn, "4");
    snprintf(timeout, sizeof timeout, "%d", o->timeout_s > 0 ? o->timeout_s : 10);
    argv[n++] = helper;
    argv[n++] = "--sock"; argv[n++] = sockn;
    argv[n++] = "--status"; argv[n++] = statn;
    argv[n++] = "--timeout"; argv[n++] = timeout;
    if (o->ca && *o->ca) { argv[n++] = "--ca"; argv[n++] = o->ca; }
    if (o->pin && *o->pin) { argv[n++] = "--pin"; argv[n++] = o->pin; }
    if (o->insecure) argv[n++] = "--insecure";
    if (o->no_sni) argv[n++] = "--no-sni";
    else if (o->sni && *o->sni) { argv[n++] = "--sni"; argv[n++] = o->sni; }
    if (o->alpn && *o->alpn) { argv[n++] = "--alpn"; argv[n++] = o->alpn; }
    if (o->tls13) argv[n++] = "--tls13";
    if (o->tls12) argv[n++] = "--tls12";
    if (o->cert && *o->cert && o->key && *o->key) { argv[n++] = "--cert"; argv[n++] = o->cert; argv[n++] = "--key"; argv[n++] = o->key; }
    if (tcp >= 0) { argv[n++] = "--fd"; argv[n++] = fdn; }
    argv[n++] = host;
    if (port) argv[n++] = port;
    argv[n] = NULL;

    /* each moved above 9 first: one of them may already be 3, 4 or 5, and be overwritten by
     * putting another there before it had been copied */
    int a3 = fcntl(sv[1], F_DUPFD_CLOEXEC, 10), a4 = fcntl(st[1], F_DUPFD_CLOEXEC, 10);
    int a5 = tcp >= 0 ? fcntl(tcp, F_DUPFD_CLOEXEC, 10) : -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, a3, 3);
    posix_spawn_file_actions_adddup2(&fa, a4, 4);
    if (a5 >= 0) posix_spawn_file_actions_adddup2(&fa, a5, 5);   /* the caller's connection, the helper's own copy */
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    pid_t pid;
    int e = posix_spawn(&pid, helper, &fa, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(sv[1]);
    close(st[1]);
    if (a3 >= 0) close(a3);
    if (a4 >= 0) close(a4);
    if (a5 >= 0) close(a5);
    if (e || a3 < 0 || a4 < 0 || (tcp >= 0 && a5 < 0)) {
        close(sv[0]);
        close(st[0]);
        snprintf(err, errn, "t48-tls would not start");
        return -1;
    }

    /* its one line: ok ..., or error KIND WORDS */
    char line[512];
    size_t got = 0;
    int wait_ms = ((o->timeout_s > 0 ? o->timeout_s : 10) * 2 + 2) * 1000;
    while (got < sizeof line - 1) {
        struct pollfd pf = {st[0], POLLIN, 0};
        int r = poll(&pf, 1, wait_ms);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        ssize_t k = read(st[0], line + got, sizeof line - 1 - got);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        got += (size_t)k;
        if (memchr(line, '\n', got)) break;
    }
    close(st[0]);
    line[got] = 0;
    line[strcspn(line, "\n")] = 0;
    if (strncmp(line, "ok ", 3)) {
        const char *w = !strncmp(line, "error ", 6) ? line + 6 : line;
        const char *words = strchr(w, ' ');
        snprintf(err, errn, "%s", words ? words + 1 : *w ? w : "TLS failed");
        if (info) snprintf(info->failure, sizeof info->failure, "%.*s", words ? (int)(words - w) : 0, w);
        close(sv[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }
    if (info) sscanf(line + 3, "%15s %63s %31s %64s", info->version, info->cipher, info->alpn, info->fingerprint);
    for (int i = 0; i < NHELPERS; i++)
        if (helpers[i].pid <= 0) { helpers[i].fd = sv[0]; helpers[i].pid = pid; break; }
    return sv[0];
}

int t48_tls_connect(const char *host, const char *port, const t48_tls_opts *o, t48_tls_info *info, char *err, size_t errn)
{
    return spawn(host, port, -1, o, info, err, errn);
}

int t48_tls_wrap(int tcp, const char *host, const t48_tls_opts *o, t48_tls_info *info, char *err, size_t errn)
{
    if (tcp < 0) { snprintf(err, errn, "No connection"); return -1; }
    int fd = spawn(host, NULL, tcp, o, info, err, errn);
    if (fd >= 0) close(tcp);   /* the helper has it now */
    return fd;
}

void t48_tls_close(int fd)
{
    if (fd < 0) return;
    close(fd);   /* the helper sees the plain side close, says close_notify and goes */
    for (int i = 0; i < NHELPERS; i++)
        if (helpers[i].pid > 0 && helpers[i].fd == fd) {
            /* give it a moment to go by itself, then make sure */
            for (int k = 0; k < 20 && waitpid(helpers[i].pid, NULL, WNOHANG) == 0; k++) usleep(5000);
            if (waitpid(helpers[i].pid, NULL, WNOHANG) == 0) { kill(helpers[i].pid, SIGKILL); waitpid(helpers[i].pid, NULL, 0); }
            helpers[i].pid = 0;
        }
}
