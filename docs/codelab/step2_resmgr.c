/* step2_resmgr.c - the final server. One thread, one dispatch loop, three jobs:
 *   1. answers DEMO_MSG_PING from step1_ipc's client       (message_attach)
 *   2. publishes live stats as a file: cat /dev/demo        (resmgr_attach)
 *   3. a 10 ms timer: measures its own latency, heartbeats   (pulse_attach)
 *   ./step2_resmgr [-F] [-n]   -F: fixed-priority channel (no priority inheritance), step 4
 *                              -n: no timer (its priority-20 pulse would lift the server), step 4 */
#include <fcntl.h>
#include <sys/iofunc.h>      /* before dispatch.h, so RESMGR_OCB_T means iofunc_ocb_t */
#include <sys/dispatch.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>

#include "common.h"

#define SERVER_PRIO 20
#define TICK_US     10000u
#define WINDOW      1000                     /* latency over the last 1000 ticks = 10 s */

static demo_health_t *g_health;              /* NULL until the watchdog (step 3) creates it */
static uint64_t       g_served, g_next_tick_us;
static uint32_t       g_late_us[WINDOW], g_n, g_pos, g_work_max_us;

/* ---- 1. the PING message ---------------------------------------------------------- */
static int on_ping(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)code; (void)flags; (void)handle;
    demo_req_t req;
    if (MsgRead(ctp->rcvid, &req, sizeof req, 0) != (ssize_t)sizeof req) { MsgError(ctp->rcvid, EBADMSG); return 0; }

    /* Step 4: deterministic busy work, so priority inheritance has time to show. */
    uint64_t t0 = now_us();
    if (req.work_us > 1000000u) req.work_us = 1000000u;
    while (now_us() - t0 < req.work_us) { }
    uint32_t took = (uint32_t)(now_us() - t0);
    if (req.work_us && took > g_work_max_us) g_work_max_us = took;

    demo_reply_t r = {.seq = req.seq, .server_pid = getpid(), .served = ++g_served, .work_took_us = took};
    MsgReply(ctp->rcvid, EOK, &r, sizeof r);
    return 0;
}

/* ---- 3. the 10 ms timer ---------------------------------------------------------- */
static void health_attach(void)
{
    int fd = shm_open(DEMO_HEALTH, O_RDWR, 0);      /* never create it: that's the watchdog's job */
    if (fd == -1) return;
    void *p = mmap(NULL, sizeof *g_health, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p != MAP_FAILED) g_health = p;
}

static int on_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;
    uint64_t now = now_us();
    if (g_next_tick_us == 0 || now > g_next_tick_us + 100u * TICK_US) g_next_tick_us = now;   /* (re)start */
    uint64_t late = now > g_next_tick_us ? now - g_next_tick_us : 0;
    g_next_tick_us += TICK_US;
    g_late_us[g_pos] = late > UINT32_MAX ? UINT32_MAX : (uint32_t)late;
    g_pos = (g_pos + 1u) % WINDOW;
    if (g_n < WINDOW) g_n++;

    if (!g_health && g_n % 100u == 1u) health_attach();            /* look for it once a second */
    if (g_health) {
        atomic_store(&g_health->pid, getpid());
        atomic_fetch_add(&g_health->beat, 1);
    }
    return 0;
}

/* ---- 2. /dev/demo ------------------------------------------------------------------ */
static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    /* The whole text fits in one read (< 512 bytes). Format it only at offset 0, and answer
     * every later read with 0 bytes (end of file): re-formatting at a later offset could hand
     * cat a stray byte if a number grew a digit in between. Bigger output would need a
     * snapshot kept per open file (per OCB). */
    if (ocb->offset > 0) { MsgReply(ctp->rcvid, 0, NULL, 0); return _RESMGR_NOREPLY; }

    static uint32_t sorted[WINDOW];               /* one thread runs every handler, so no race */
    uint32_t n = g_n;
    memcpy(sorted, g_late_us, n * sizeof sorted[0]);
    qsort(sorted, n, sizeof sorted[0], cmp_u32);
    char text[512];
    int len = snprintf(text, sizeof text,
        "pid            %d\n"
        "requests       %llu\n"
        "timer late us  p50 %u  p99 %u  max %u   (last %u ticks of 10 ms)\n"
        "slowest work   %u us\n"
        "heartbeat      %s\n",
        getpid(), (unsigned long long)g_served,
        n ? sorted[n / 2] : 0, n ? sorted[(n * 99u) / 100u] : 0, n ? sorted[n - 1] : 0, n,
        g_work_max_us, g_health ? "on (watchdog found)" : "off (no watchdog)");
    if (len < 0) len = 0;
    if ((size_t)len >= sizeof text) len = (int)sizeof text - 1;   /* snprintf cut it short: never reply past text */
    size_t want = (size_t)_IO_READ_GET_NBYTES(msg);
    size_t out = (size_t)len < want ? (size_t)len : want;
    ocb->offset += (off_t)out;
    MsgReply(ctp->rcvid, (long)out, text, out);
    return _RESMGR_NOREPLY;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    need_root("step2_resmgr");
    int fixed = 0, timer = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-F")) fixed = 1;
        else if (!strcmp(argv[i], "-n")) timer = 0;
        else { fprintf(stderr, "usage: step2_resmgr [-F] [-n]\n"); return 2; }
    }

    /* The channel. dispatch_create() makes one with priority inheritance on; to switch it off
     * we create it ourselves, keeping the two flags the resource-manager layer relies on. */
    dispatch_t *dpp;
    if (fixed) {
        int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
        if (chid == -1) { perror("ChannelCreate"); return 1; }
        dpp = dispatch_create_channel(chid, 0);
    } else {
        dpp = dispatch_create();
    }
    if (!dpp) { perror("dispatch_create"); return 1; }

    /* 1. The name. The resource-manager layer answers _IO_CONNECT and disconnects for us. */
    if (!name_attach(dpp, DEMO_NAME, 0)) { perror("name_attach (already running?)"); return 1; }
    if (message_attach(dpp, NULL, DEMO_MSG_PING, DEMO_MSG_PING, on_ping, NULL) == -1) {
        perror("message_attach");
        return 1;
    }

    /* 2. /dev/demo, readable by root only. */
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t      iof;
    static iofunc_attr_t          attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iof.read = io_read;
    iofunc_attr_init(&attr, S_IFNAM | 0400, NULL, NULL);
    if (resmgr_attach(dpp, NULL, DEMO_DEV, _FTYPE_ANY, 0, &cf, &iof, &attr) == -1) {
        perror("resmgr_attach " DEMO_DEV);
        return 1;
    }

    /* 3. A 10 ms timer that delivers a pulse to our own channel, at our own priority. */
    if (set_my_priority(SCHED_FIFO, SERVER_PRIO) != 0) { fprintf(stderr, "cannot set SCHED_FIFO %d\n", SERVER_PRIO); return 1; }
    if (timer) {
        int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_tick, NULL);
        int self = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
        if (code == -1 || self == -1) { perror("pulse_attach/message_connect"); return 1; }
        struct sigevent ev;
        SIGEV_PULSE_INIT(&ev, self, SERVER_PRIO, code, 0);
        timer_t tid;
        struct itimerspec its = {.it_value = {0, TICK_US * 1000}, .it_interval = {0, TICK_US * 1000}};
        if (timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1 || timer_settime(tid, 0, &its, NULL) == -1) {
            perror("timer");
            return 1;
        }
    }

    printf("server: pid %d, SCHED_FIFO %d, %s channel, %s, %s%s\n", getpid(), SERVER_PRIO,
           fixed ? "FIXED-priority" : "priority-inheriting", DEMO_DEV, "/dev/name/local/" DEMO_NAME,
           timer ? "" : ", no timer");

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if (!(ctp = dispatch_block(ctp))) { perror("dispatch_block"); return 1; }
        dispatch_handler(ctp);
    }
}
