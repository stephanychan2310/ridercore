/* udp_probe.c - receive and validate RiderCore packets on QNX; measures packet
 * inter-arrival with ClockCycles().   udp_probe [port] */
#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "rider_proto.h"

#ifdef __QNXNTO__
#include <sys/neutrino.h>
#include <sys/syspage.h>
static uint64_t now_cycles(void) { return ClockCycles(); }
static double cycles_per_sec(void) { return (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec; }
#else
static uint64_t now_cycles(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}
static double cycles_per_sec(void) { return 1e9; }
#endif

static volatile sig_atomic_t g_stop;
static void on_sigint(int sig) { (void)sig; g_stop = 1; }

static const char *validate(const uint8_t *buf, ssize_t n, rider_sample_t *out)
{
    if (n != (ssize_t)sizeof(rider_sample_t)) return "bad length";
    memcpy(out, buf, sizeof *out);
    if (out->magic != RIDER_MAGIC) return "bad magic";
    if (out->version != RIDER_PROTO_VER) return "bad version";
    const float f[] = {out->ax, out->ay, out->az, out->gx, out->gy, out->gz, out->speed_mps, out->lean_deg};
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++)
        if (!isfinite(f[i])) return "non-finite value";
    return NULL;
}

int main(int argc, char **argv)
{
    int port = argc > 1 ? atoi(argv[1]) : (int)RIDER_UDP_PORT;
    struct utsname u;
    if (uname(&u) == 0) printf("udp_probe on %s %s %s (%s)\n", u.sysname, u.release, u.version, u.machine);

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) { perror("bind"); return 1; }
    struct sigaction sa;                    /* no SA_RESTART: Ctrl+C must interrupt an idle recv() */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);

    const double cps = cycles_per_sec();
    printf("listening on UDP port %d. Ctrl+C to stop.\n", port);

    uint64_t rx = 0, bad = 0, lost = 0, last_cyc = 0, gaps = 0;
    uint32_t last_seq = 0;
    double gap_min = 1e9, gap_max = 0, gap_sum = 0;

    while (!g_stop) {
        uint8_t buf[256];
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        uint64_t cyc = now_cycles();
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("recv");
            break;
        }
        rider_sample_t s;
        const char *err = validate(buf, n, &s);
        if (err) {
            bad++;
            printf("rejected %zd bytes: %s\n", n, err);
            continue;
        }
        if (rx > 0) {
            if (s.seq > last_seq + 1) lost += s.seq - last_seq - 1;
            double ms = (double)(cyc - last_cyc) * 1000.0 / cps;
            if (ms < gap_min) gap_min = ms;
            if (ms > gap_max) gap_max = ms;
            gap_sum += ms;
            gaps++;
        }
        last_seq = s.seq;
        last_cyc = cyc;
        if (++rx % 50 == 1)
            printf("seq=%6" PRIu32 " |a|=%5.2fg speed=%5.1fkm/h lean=%6.1f\n", s.seq,
                   (double)sqrtf(s.ax * s.ax + s.ay * s.ay + s.az * s.az), (double)s.speed_mps * 3.6,
                   (double)s.lean_deg);
    }
    printf("\nsummary: %" PRIu64 " ok, %" PRIu64 " lost, %" PRIu64 " rejected\n", rx, lost, bad);
    if (gaps) printf("inter-arrival: min %.2f ms, avg %.2f ms, max %.2f ms\n", gap_min, gap_sum / (double)gaps, gap_max);
    close(fd);
    return 0;
}
