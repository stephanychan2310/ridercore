/* ringdump.c - read sensord's ring from a separate process, read-only.
 *   ringdump [-n N]   newest N samples      ringdump -f   follow
 *   ringdump -W       try to write (demo: the MMU stops it with SIGSEGV) */
#include <inttypes.h>
#include <math.h>
#include <sys/syspage.h>

#include "rcutil.h"

static double g_cps;

static void print_entry(const ring_entry_t *e)
{
    const rider_sample_t *s = &e->s;
    printf("ring#%-8" PRIu64 " sender#%-7" PRIu32 " t=%7.2fs |a|=%6.2fg speed=%5.1fkm/h lean=%6.1f age=%8.1fms\n",
        e->seq, s->seq, (double)s->sim_ts_us / 1e6, sqrt((double)(s->ax * s->ax + s->ay * s->ay + s->az * s->az)),
        (double)s->speed_mps * 3.6, (double)s->lean_deg, (double)(ClockCycles() - e->rx_cycles) * 1000.0 / g_cps);
}

int main(int argc, char **argv)
{
    int n = 10, follow = 0, try_write = 0, opt;
    while ((opt = getopt(argc, argv, "n:fW")) != -1) {
        switch (opt) {
        case 'n': n = rc_parse_int("ringdump", optarg, 1, (long)RING_SLOTS - 1, "N"); break;
        case 'f': follow = 1; break;
        case 'W': try_write = 1; break;
        default:  fprintf(stderr, "usage: ringdump [-n N] [-f] [-W]\n"); return 2;
        }
    }
    g_cps = (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    const ring_t *r = rc_ring_open_ro();
    if (!r) {
        fprintf(stderr, "ringdump: no ring at %s%s (is sensord running?)\n", RC_SHM_SHOWN_AS, RC_SHM_RING);
        return 1;
    }
    if (try_write) {
        printf("ringdump: ring is mapped read-only; attempting a write (expect SIGSEGV)...\n");
        fflush(stdout);
        ((volatile ring_t *)r)->magic = 0;
        printf("ringdump: write succeeded?!\n");
        return 1;
    }

    uint64_t head = ring_head(r);
    printf("ring %s%s: head %" PRIu64 ", %u slots, read-only reader pid %d\n", RC_SHM_SHOWN_AS, RC_SHM_RING, head, RING_SLOTS, getpid());
    ring_entry_t e;
    for (uint64_t q = head > (uint64_t)n ? head - (uint64_t)n : 0; q < head; q++)
        if (ring_get(r, q, &e) == RING_OK) print_entry(&e);
    if (!follow) return 0;

    for (uint64_t next = head;; usleep(100000)) {
        uint64_t h = ring_head(r);
        for (; next < h; next++) {
            ring_status_t st = ring_get(r, next, &e);
            if (st == RING_OVERRUN) {
                next = h > RING_SLOTS / 2 ? h - RING_SLOTS / 2 : 0;
                printf("ringdump: overrun, skipping ahead\n");
                break;
            }
            if (st == RING_OK && next % 25u == 0) print_entry(&e);
        }
    }
}
