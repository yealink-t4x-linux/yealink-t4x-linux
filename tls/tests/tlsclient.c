// SPDX-License-Identifier: AGPL-3.0-or-later
/* An app's side of t48-tls, through libt48 (tests/test_tls.sh):
 *   tlsclient HOST PORT CA|- PIN|- TEXT    prints the outcome, then what came back for TEXT */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "t48.h"

int main(int argc, char **argv)
{
    if (argc < 6) return 2;
    t48_tls_opts o = {0};
    t48_tls_info info;
    char err[200], b[256];
    if (strcmp(argv[3], "-")) o.ca = argv[3];
    if (strcmp(argv[4], "-")) o.pin = argv[4];
    o.timeout_s = 5;
    printf("helper %s\n", t48_tls_ok() ? "yes" : "no");
    int fd = t48_tls_connect(argv[1], argv[2], &o, &info, err, sizeof err);
    if (fd < 0) { printf("failed %s: %s\n", info.failure, err); return 1; }
    printf("ok %s %s\n", info.version, info.fingerprint);
    size_t n = strlen(argv[5]);
    if (write(fd, argv[5], n) != (ssize_t)n) return 1;
    size_t got = 0;
    while (got < n) {
        ssize_t k = read(fd, b + got, sizeof b - 1 - got);
        if (k <= 0) break;
        got += (size_t)k;
    }
    b[got] = 0;
    printf("back %s\n", b);
    t48_tls_close(fd);
    return 0;
}
