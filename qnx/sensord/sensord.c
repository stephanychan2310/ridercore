/* sensord.c - RiderCore sensor intake (QNX 8.0).
 *   udp thread (SCHED_FIFO 45): recv -> ClockCycles() -> validate -> shared ring ->
 *                               pulse crashd. 100 ms socket timeout keeps it heartbeating.
 *   connect thread:             finds crashd by name, reconnects after restarts.
 *   main thread:                resource manager /dev/rider (read-only status).
 * The ring survives a sensord restart (ring_recover). UDP stands in for a wired IMU.
 *   sensord [-p port] [-P priority] [-v]      (run as root) */
#include <inttypes.h>
#include <math.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <sys/iofunc.h>   /* before dispatch.h, so RESMGR_OCB_T is iofunc_ocb_t */
#include <sys/dispatch.h>
#include <sys/syspage.h>

#include "health.h"
#include "rcutil.h"
#include "rider_proto.h"

#define HIST_BUCKET_US 100u
#define HIST_N         1000u      /* 0..100 ms + overflow */
#define PAUSE_US       500000u    /* gaps above this = sender paused */
#define MAX_ACCEL_G    64.0f
#define MAX_GYRO_DPS   5000.0f
#define MAX_SPEED_MPS  100.0f
#define MAX_LEAN_DEG   180.0f

static struct {
    _Atomic uint64_t ok, lost, bad_len, bad_magic, bad_ver, bad_nan, bad_range;
    _Atomic uint64_t pauses, sender_restarts, pulses, pulse_errors, connects, gap_max_us;
    _Atomic uint32_t hist[HIST_N + 1];
} g_st;

static ring_t      *g_ring;
static rc_health_t *g_health;
static double       g_cps;
static atomic_int   g_coid = -1, g_stale_coid = -1;
static int          g_port = (int)RIDER_UDP_PORT, g_prio = RC_PRIO_SENSORD;
static int          g_prio_ok, g_ring_reused, g_verbose;

static uint64_t cyc_to_us(uint64_t c) { return (uint64_t)((double)c * 1e6 / g_cps); }

static ring_t *ring_open(void)
{
    int fd = shm_open(RC_SHM_RING, O_RDWR | O_CREAT, 0644);
    if (fd == -1) rc_die("sensord", "shm_open");
    struct stat st;
    if (fstat(fd, &st) == -1) rc_die("sensord", "fstat");
    int fresh = st.st_size < (off_t)sizeof(ring_t);
    if (fresh && ftruncate(fd, (off_t)sizeof(ring_t)) == -1) rc_die("sensord", "ftruncate");
    ring_t *r = mmap(NULL, sizeof(ring_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (r == MAP_FAILED) rc_die("sensord", "mmap");
    close(fd);
    if (fresh || r->magic != RING_MAGIC || r->slots != RING_SLOTS) {
        ring_init(r);
    } else {
        ring_recover(r);
        g_ring_reused = 1;
    }
    return r;
}

static int sample_ok(const uint8_t *buf, ssize_t n, rider_sample_t *s)
{
    if (n != (ssize_t)sizeof *s) { atomic_fetch_add(&g_st.bad_len, 1); return 0; }
    memcpy(s, buf, sizeof *s);
    if (s->magic != RIDER_MAGIC) { atomic_fetch_add(&g_st.bad_magic, 1); return 0; }
    if (s->version != RIDER_PROTO_VER) { atomic_fetch_add(&g_st.bad_ver, 1); return 0; }
    const float f[] = {s->ax, s->ay, s->az, s->gx, s->gy, s->gz, s->speed_mps, s->lean_deg};

    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++)
        if (!isfinite(f[i])) { atomic_fetch_add(&g_st.bad_nan, 1); return 0;
    }

    if (fabsf(s->ax) > MAX_ACCEL_G || fabsf(s->ay) > MAX_ACCEL_G || fabsf(s->az) > MAX_ACCEL_G ||
        fabsf(s->gx) > MAX_GYRO_DPS || fabsf(s->gy) > MAX_GYRO_DPS || fabsf(s->gz) > MAX_GYRO_DPS ||
        fabsf(s->lean_deg) > MAX_LEAN_DEG || s->speed_mps < 0.0f || s->speed_mps > MAX_SPEED_MPS) {
        atomic_fetch_add(&g_st.bad_range, 1);
        return 0;
    }
    return 1;
}

static void *udp_thread(void *arg)
{
    (void)arg;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd == -1) rc_die("sensord", "socket");
    int rcvbuf = 256 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    struct timeval tv = {0, (suseconds_t)(RC_HEALTH_BEAT_MS * 1000u)};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)g_port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) == -1) rc_die("sensord", "bind");

    uint64_t last_cyc = 0;
    uint32_t last_seq = 0;
    int have_last = 0;
    for (;;) {
        rc_health_beat(g_health, RC_P_SENSORD);
        uint8_t buf[256];
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        uint64_t now = ClockCycles();
        if (n == -1) {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) usleep(100000);
            continue;
        }
        rider_sample_t s;
        if (!sample_ok(buf, n, &s)) continue;
        uint64_t seq = ring_push(g_ring, &s, now);
        atomic_fetch_add(&g_st.ok, 1);

        if (have_last) {
            if (s.seq > last_seq + 1u) atomic_fetch_add(&g_st.lost, s.seq - last_seq - 1u);
            else if (s.seq <= last_seq) atomic_fetch_add(&g_st.sender_restarts, 1);
            uint64_t gap = cyc_to_us(now - last_cyc);
            if (gap > PAUSE_US) {
                atomic_fetch_add(&g_st.pauses, 1);
            } else {
                uint64_t b = gap / HIST_BUCKET_US;
                atomic_fetch_add(&g_st.hist[b > HIST_N ? HIST_N : b], 1);
                if (gap > atomic_load(&g_st.gap_max_us)) atomic_store(&g_st.gap_max_us, gap);
            }
        }
        have_last = 1;
        last_seq = s.seq;
        last_cyc = now;

        int coid = atomic_load(&g_coid);   /* a pulse never blocks; sent at crashd's priority */
        if (coid != -1) {
            if (MsgSendPulse(coid, RC_PRIO_CRASHD, RC_PULSE_DATA_READY, (int)(seq & 0x7fffffffu)) == -1) {
                atomic_fetch_add(&g_st.pulse_errors, 1);
                atomic_store(&g_coid, -1);
                atomic_store(&g_stale_coid, coid);
            } else {
                atomic_fetch_add(&g_st.pulses, 1);
            }
        }
    }
    return NULL;
}

static void *connect_thread(void *arg)
{
    (void)arg;
    for (;;) {
        int stale = atomic_exchange(&g_stale_coid, -1);
        if (stale != -1) name_close(stale);
        if (atomic_load(&g_coid) == -1) {
            int c = name_open(RC_CRASHD_NAME, 0);
            if (c != -1) {
                atomic_store(&g_coid, c);
                atomic_fetch_add(&g_st.connects, 1);
            }
        }
        if (g_verbose) {
            uint64_t head = ring_head(g_ring);
            ring_entry_t e;
            if (head > 0 && ring_get(g_ring, head - 1, &e) == RING_OK)
                printf("sensord: %" PRIu64 " ok, seq %" PRIu32 " speed %.1f km/h lean %.1f\n",
                    atomic_load(&g_st.ok), e.s.seq, (double)e.s.speed_mps * 3.6, (double)e.s.lean_deg);
        }
        usleep(500000);
    }
    return NULL;
}

static double hist_percentile(const uint32_t *h, uint64_t total, double p)
{
    if (total == 0) return 0.0;
    uint64_t want = (uint64_t)ceil(p * (double)total), cum = 0;
    for (uint32_t b = 0; b <= HIST_N; b++) {
        cum += h[b];
        if (cum >= want) return ((double)b + 0.5) * HIST_BUCKET_US / 1000.0;
    }
    return (double)(HIST_N * HIST_BUCKET_US) / 1000.0;
}

#define OUT(...)                                                                  \
    do {                                                                          \
        int k_ = snprintf(out + len, cap - len, __VA_ARGS__);                     \
        if (k_ > 0) len += ((size_t)k_ < cap - len) ? (size_t)k_ : cap - len - 1; \
    } while (0)

static size_t format_status(char *out, size_t cap)
{
    size_t len = 0;
    OUT("RiderCore sensord  (QNX resource manager %s)\n", RC_DEV_RIDER);

    uint64_t head = ring_head(g_ring);
    ring_entry_t e;
    if (head > 0 && ring_get(g_ring, head - 1, &e) == RING_OK) {
        const rider_sample_t *s = &e.s;
        OUT("latest   seq %" PRIu32 "  t=%.2fs  |a| %.2f g  speed %.1f km/h  lean %.1f deg  (age %.1f ms)\n",
            s->seq, (double)s->sim_ts_us / 1e6, sqrt((double)(s->ax * s->ax + s->ay * s->ay + s->az * s->az)),
            (double)s->speed_mps * 3.6, (double)s->lean_deg, (double)cyc_to_us(ClockCycles() - e.rx_cycles) / 1000.0);
    } else {
        OUT("latest   (no samples yet)\n");
    }

    uint64_t bl = atomic_load(&g_st.bad_len), bm = atomic_load(&g_st.bad_magic), bv = atomic_load(&g_st.bad_ver);
    uint64_t bn = atomic_load(&g_st.bad_nan), br = atomic_load(&g_st.bad_range);
    OUT("packets  %" PRIu64 " ok, %" PRIu64 " lost, %" PRIu64 " rejected (length %" PRIu64 ", magic %" PRIu64
        ", version %" PRIu64 ", non-finite %" PRIu64 ", range %" PRIu64 ")\n",
        atomic_load(&g_st.ok), atomic_load(&g_st.lost), bl + bm + bv + bn + br, bl, bm, bv, bn, br);

    static uint32_t h[HIST_N + 1];
    uint64_t total = 0;
    for (uint32_t b = 0; b <= HIST_N; b++) total += (h[b] = atomic_load(&g_st.hist[b]));
    OUT("jitter   inter-arrival ms: p50 %.1f  p95 %.1f  p99 %.1f  max %.1f  (n=%" PRIu64 ", %" PRIu64
        " pauses >%u ms excluded)\n",
        hist_percentile(h, total, 0.50), hist_percentile(h, total, 0.95), hist_percentile(h, total, 0.99),
        (double)atomic_load(&g_st.gap_max_us) / 1000.0, total, atomic_load(&g_st.pauses), PAUSE_US / 1000u);
    OUT("ring     %s%s  head %" PRIu64 "  (%u slots = %.2f s)%s\n", RC_SHM_SHOWN_AS, RC_SHM_RING, head, RING_SLOTS,
        (double)RING_SLOTS / RIDER_RATE_HZ, g_ring_reused ? "  [reattached after restart]" : "");
    OUT("crashd   %s  pulses %" PRIu64 "  errors %" PRIu64 "  connects %" PRIu64 "\n",
        atomic_load(&g_coid) != -1 ? "connected" : "not connected", atomic_load(&g_st.pulses),
        atomic_load(&g_st.pulse_errors), atomic_load(&g_st.connects));

    if (g_prio_ok) OUT("sched    udp thread SCHED_FIFO priority %d\n", g_prio);
    else           OUT("sched    udp thread default priority (run as root for SCHED_FIFO)\n");
    return len;
}

/* One snapshot per open, served in pieces so small reads see consistent text. */
static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    static char text[2048];
    static size_t text_len;
    static const void *text_ocb;
    if (ocb->offset == 0) {
        text_len = format_status(text, sizeof text);
        text_ocb = ocb;
    } else if (text_ocb != ocb) {
        MsgReply(ctp->rcvid, 0, NULL, 0);
        return _RESMGR_NOREPLY;
    }
    size_t off = (size_t)ocb->offset;
    size_t avail = off < text_len ? text_len - off : 0;
    size_t want = (size_t)_IO_READ_GET_NBYTES(msg);
    size_t n = avail < want ? avail : want;
    ocb->offset += (off_t)n;
    if (n > 0) ocb->attr->flags |= IOFUNC_ATTR_ATIME;
    MsgReply(ctp->rcvid, (long)n, text + off, n);
    return _RESMGR_NOREPLY;
}

static void run_resmgr(void)
{
    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    static iofunc_attr_t attr;

    dispatch_t *dpp = dispatch_create();
    if (!dpp) rc_die("sensord", "dispatch_create");
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    iofunc_attr_init(&attr, S_IFNAM | 0444, NULL, NULL);
    if (resmgr_attach(dpp, &rattr, RC_DEV_RIDER, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) == -1)
        rc_die("sensord", "resmgr_attach " RC_DEV_RIDER);
    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (!ctp) rc_die("sensord", "dispatch_context_alloc");
    for (;;) {
        if (!(ctp = dispatch_block(ctp))) rc_die("sensord", "dispatch_block");
        dispatch_handler(ctp);
    }
}

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "p:P:v")) != -1) {
        switch (opt) {
        case 'p': g_port = rc_parse_int("sensord", optarg, 1, 65535, "port"); break;
        case 'P': g_prio = rc_parse_int("sensord", optarg, 1, RC_PRIO_SUPERVISOR - 1, "priority"); break;
        case 'v': g_verbose = 1; break;
        default:
            fprintf(stderr, "usage: sensord [-p port] [-P priority 1-%d] [-v]\n", RC_PRIO_SUPERVISOR - 1);
            return 2;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    if (access(RC_DEV_RIDER, F_OK) == 0) {   /* the ring must have exactly one writer */
        fprintf(stderr, "sensord: %s exists - another sensord is running\n", RC_DEV_RIDER);
        return 1;
    }
    g_cps = (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    g_ring = ring_open();
    g_health = rc_health_open();

    pthread_t tid, cid;
    pthread_attr_t pa;
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = g_prio;
    pthread_attr_init(&pa);
    pthread_attr_setinheritsched(&pa, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&pa, SCHED_FIFO);
    pthread_attr_setschedparam(&pa, &sp);

    if (pthread_create(&tid, &pa, udp_thread, NULL) == 0) g_prio_ok = 1;
    else if (pthread_create(&tid, NULL, udp_thread, NULL) != 0) rc_die("sensord", "pthread_create");
    pthread_attr_destroy(&pa);
    pthread_setname_np(tid, "udp");
    if (pthread_create(&cid, NULL, connect_thread, NULL) != 0) rc_die("sensord", "pthread_create");
    pthread_setname_np(cid, "connect");

    printf("sensord: UDP port %d | ring %s%s (%s) | udp thread %s | serving %s\n", g_port, RC_SHM_SHOWN_AS,
        RC_SHM_RING, g_ring_reused ? "reattached" : "new", g_prio_ok ? "SCHED_FIFO" : "default priority", RC_DEV_RIDER);
    fflush(stdout);
    run_resmgr();
    return 0;
}
