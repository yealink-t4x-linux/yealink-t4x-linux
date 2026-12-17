// SPDX-License-Identifier: AGPL-3.0-or-later
/* /init for kernel6/qemu-igmp-test.sh (issue 127): the only program in its root
 * filesystem. It brings up eth0 as QEMU's user network expects (10.0.2.15/24),
 * joins 239.1.2.3 there, waits for the report to go, prints /proc/net/igmp
 * between two marks for the test to read, and restarts, which ends QEMU
 * (-no-reboot). Built with the kernel's own nolibc, so it needs no C library:
 *   gcc -static -nostdlib -include nolibc.h ... igmp-init.c -lgcc */
#define AF_INET 2
#define SOCK_DGRAM 2
#define IPPROTO_IP 0
#define IP_ADD_MEMBERSHIP 35
#define SIOCGIFFLAGS 0x8913
#define SIOCSIFFLAGS 0x8914
#define SIOCSIFADDR 0x8916
#define SIOCSIFNETMASK 0x891c
#define IFF_UP 0x1

struct in4 { unsigned short family, port; unsigned char addr[4]; unsigned char zero[8]; };
struct ifr { char name[16]; union { struct in4 a; short flags; char pad[24]; } u; };
struct mreq { unsigned char group[4], iface[4]; };

static void say(const char *s) { write(1, s, strlen(s)); }

static int set_addr(int fd, unsigned long req, unsigned char a, unsigned char b, unsigned char c, unsigned char d)
{
    struct ifr r;
    memset(&r, 0, sizeof r);
    strcpy(r.name, "eth0");
    r.u.a.family = AF_INET;
    r.u.a.addr[0] = a; r.u.a.addr[1] = b; r.u.a.addr[2] = c; r.u.a.addr[3] = d;
    return ioctl(fd, req, &r);
}

int main(void)
{
    static char buf[4096];
    mkdir("/dev", 0755);
    mknod("/dev/console", 020600, makedev(5, 1));
    int con = open("/dev/console", O_RDWR);
    if (con >= 0) { dup2(con, 0); dup2(con, 1); dup2(con, 2); }
    mkdir("/proc", 0555);
    mount("proc", "/proc", "proc", 0, 0);

    int fd = my_syscall3(__NR_socket, AF_INET, SOCK_DGRAM, 0);
    struct ifr r;
    memset(&r, 0, sizeof r);
    strcpy(r.name, "eth0");
    int ok = fd >= 0 && set_addr(fd, SIOCSIFADDR, 10, 0, 2, 15) == 0 && set_addr(fd, SIOCSIFNETMASK, 255, 255, 255, 0) == 0 &&
             ioctl(fd, SIOCGIFFLAGS, &r) == 0;
    r.u.flags |= IFF_UP;
    ok = ok && ioctl(fd, SIOCSIFFLAGS, &r) == 0;
    say(ok ? "igmp-init: eth0 up\n" : "igmp-init: eth0 not up\n");
    sleep(1);
    struct mreq m = {{239, 1, 2, 3}, {10, 0, 2, 15}};
    long j = my_syscall5(__NR_setsockopt, fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, (long)&m, sizeof m);
    say(j == 0 ? "igmp-init: joined 239.1.2.3\n" : "igmp-init: join failed\n");
    sleep(3);   /* the first report at once, and again within the unsolicited report interval */
    say("IGMP-BEGIN\n");
    int p = open("/proc/net/igmp", O_RDONLY);
    if (p < 0) say("no /proc/net/igmp\n");
    for (ssize_t k; p >= 0 && (k = read(p, buf, sizeof buf)) > 0;) write(1, buf, k);
    say("IGMP-END\n");
    reboot(LINUX_REBOOT_CMD_RESTART);
    return 0;
}
