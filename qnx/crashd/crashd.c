/* crashd.c - RiderCore crash detection + eCall (QNX 8.0), SCHED_FIFO 50.
 * One thread receives on the channel registered as RC_CRASHD_NAME:
 *   DATA_READY (sensord, at 50): read new ring samples, run the detector, record
 *                                latency = now - the sample's QNX receive time.
 *   TICK (own 10 Hz timer, at 50): heartbeat, SENSOR LOST watchdog, eCall countdown.
 *   SUBSCRIBE / GET_STATE / SEAL_DONE / CANCEL from clients: struct copy + MsgReply.
 * Subscribers get non-blocking MsgDeliverEvent(STATE_CHANGED) and pull the state.
 *   crashd [-P priority] [-v]      (run as root) */
#include <inttypes.h>
#include <sys/dispatch.h>
#include <sys/syspage.h>

#include "detector.h"
#include "ecall.h"
#include "health.h"
#include "rcutil.h"

_Static_assert((int)EC_NORMAL == (int)RC_ST_NORMAL && (int)EC_IMPACT == (int)RC_ST_IMPACT &&
    (int)EC_COUNTDOWN == (int)RC_ST_COUNTDOWN && (int)EC_DISPATCHED == (int)RC_ST_DISPATCHED &&
    (int)EC_CANCELLED == (int)RC_ST_CANCELLED, "ecall_state_t must match rc_crash_state");
_Static_assert((int)DET_KIND_FALL == RC_KIND_FALL && (int)DET_KIND_COLLISION == RC_KIND_COLLISION &&
    (int)DET_KIND_BORDERLINE == RC_KIND_BORDERLINE, "det_kind_t must match rc_crash_kind");

#define LAT_BUCKET_US 10u
#define LAT_N         2000u     /* 0..20 ms + overflow */
#define MAX_SUBS      8

typedef struct {
    int             used, scoid, role;
    rcvid_t         rcvid;
    struct sigevent ev;
} sub_t;

typedef union {
    uint16_t           type;
    struct _pulse      pulse;
    rc_msg_hdr_t       hdr;
    rc_msg_subscribe_t sub;
    rc_msg_seal_done_t seal;
    char               raw[512];
} rc_rx_msg_t;

static name_attach_t *g_att;
static const ring_t  *g_ring;
static uint64_t       g_cursor;
static detector_t     g_det;
static ecall_t        g_ec;
static rc_state_t     g_state;
static sub_t          g_subs[MAX_SUBS];
static rc_health_t   *g_health;
static double         g_cps;
static int            g_prio = RC_PRIO_CRASHD, g_verbose;
static uint32_t       g_lat_hist[LAT_N + 1], g_last_countdown;
static uint64_t       g_lat_n, g_lat_max_us;

static uint64_t now_ms(void) { return (uint64_t)((double)ClockCycles() * 1000.0 / g_cps); }
static uint64_t cyc_to_us(uint64_t c) { return (uint64_t)((double)c * 1e6 / g_cps); }

static void ring_attach(void)
{
    if (!(g_ring = rc_ring_open_ro())) return;
    g_cursor = ring_head(g_ring);           /* start live */
    rc_log("crashd: attached to %s%s at seq %" PRIu64, RC_SHM_SHOWN_AS, RC_SHM_RING, g_cursor);
}

static uint32_t lat_percentile(double p)
{
    if (g_lat_n == 0) return 0;
    uint64_t want = (uint64_t)((double)g_lat_n * p + 0.999999), cum = 0;
    for (uint32_t b = 0; b <= LAT_N; b++)
        if ((cum += g_lat_hist[b]) >= want) return (b + 1u) * LAT_BUCKET_US;
    return LAT_N * LAT_BUCKET_US;
}

static void refresh_state(void)
{
    g_state.state = (int32_t)g_ec.state;
    g_state.countdown_s = (int32_t)ecall_countdown_s(&g_ec, now_ms());
    g_state.lat_p50_us = lat_percentile(0.50);
    g_state.lat_p95_us = lat_percentile(0.95);
    g_state.lat_p99_us = lat_percentile(0.99);
    g_state.lat_max_us = (uint32_t)g_lat_max_us;
}

static void notify_all(void)
{
    refresh_state();
    for (int i = 0; i < MAX_SUBS; i++)
        if (g_subs[i].used && MsgDeliverEvent(g_subs[i].rcvid, &g_subs[i].ev) == -1) g_subs[i].used = 0;
}

static const char *kind_str(int k)
{
    return k == RC_KIND_FALL ? "FALL" : k == RC_KIND_COLLISION ? "COLLISION" : k == RC_KIND_BORDERLINE ? "BORDERLINE" : "-";
}

static void on_detector_event(det_event_t ev, const ring_entry_t *e)
{
    if (ev == DET_EV_NONE) return;
    if (ev == DET_EV_DROP) {
        rc_log("crashd: parking drop at seq %" PRIu64 " (no alarm)", e->seq);
        return;
    }
    if (g_verbose && (ev == DET_EV_IMPACT || ev == DET_EV_CLEARED))
        rc_log("crashd: %s at seq %" PRIu64, det_event_str(ev), e->seq);

    unsigned f = ecall_on_detector(&g_ec, ev, g_det.crash.kind, now_ms());
    if (f & EC_FREEZE) {
        const det_crash_t *k = &g_det.crash;
        g_state.kind = (int32_t)k->kind;
        g_state.crash_seq = k->impact_seq;
        g_state.crash_ts_us = k->impact_ts_us;
        g_state.peak_g = k->peak_g;
        g_state.pre_speed_mps = k->pre_speed_mps;
        g_state.max_lean_deg = k->max_lean_deg;
        g_state.severity = k->severity;
        g_state.lat_e7 = e->s.lat_e7;       /* stopped: this is the crash site */
        g_state.lon_e7 = e->s.lon_e7;
        g_state.sealed = g_state.sealed_records = 0;
        memset(g_state.head, 0, sizeof g_state.head);
        memset(g_state.path, 0, sizeof g_state.path);
        rc_log("crashd: CRASH %s  crash_seq %" PRIu64 "  peak %.1f g  speed %.0f km/h  severity %d -> countdown %u s",
               kind_str(g_state.kind), g_state.crash_seq, (double)k->peak_g, (double)k->pre_speed_mps * 3.6,
               (int)k->severity, ecall_countdown_s(&g_ec, now_ms()));
    }
    if (f & EC_CHANGED) notify_all();
}

static void process_ring(void)
{
    if (!g_ring) return;
    uint64_t head = ring_head(g_ring);
    while (g_cursor < head) {
        ring_entry_t e;
        ring_status_t st = ring_get(g_ring, g_cursor, &e);
        if (st == RING_EMPTY) break;
        if (st == RING_OVERRUN) {
            rc_log("crashd: ring overrun at seq %" PRIu64 ", skipping to %" PRIu64, g_cursor, head);
            g_cursor = head;
            break;
        }
        det_event_t ev = det_step(&g_det, &e.s, e.seq);
        uint64_t lat_us = cyc_to_us(ClockCycles() - e.rx_cycles);
        uint64_t b = lat_us / LAT_BUCKET_US;
        g_lat_hist[b > LAT_N ? LAT_N : b]++;
        g_lat_n++;
        if (lat_us > g_lat_max_us) g_lat_max_us = lat_us;
        on_detector_event(ev, &e);
        g_cursor++;
    }
}

static void tick(void)
{
    rc_health_beat(g_health, RC_P_CRASHD);
    if (!g_ring) ring_attach();
    process_ring();                         /* backstop if pulses were lost */

    uint32_t age_ms = UINT32_MAX;
    if (g_ring) {
        uint64_t head = ring_head(g_ring);
        ring_entry_t e;
        if (head > 0 && ring_get(g_ring, head - 1, &e) == RING_OK) {
            uint64_t a = cyc_to_us(ClockCycles() - e.rx_cycles) / 1000u;
            age_ms = a > UINT32_MAX ? UINT32_MAX : (uint32_t)a;
        }
    }
    uint32_t lost = age_ms > RC_SENSOR_STALE_MS;
    int changed = 0;
    g_state.sensor_age_ms = age_ms;
    if (lost != g_state.sensor_lost) {
        g_state.sensor_lost = lost;
        rc_log(lost ? "crashd: SENSOR LOST (no sample for > %u ms)" : "crashd: sensor back (%u ms threshold)",
               RC_SENSOR_STALE_MS);
        changed = 1;
    }

    unsigned f = ecall_tick(&g_ec, now_ms());   /* keeps counting even if the sensor is lost */
    if (f & EC_DISPATCH)
        rc_log("crashd: >>> DISPATCH  %s  severity %d  speed %.0f km/h  location %.5f,%.5f  black box %s",
               kind_str(g_state.kind), g_state.severity, (double)g_state.pre_speed_mps * 3.6, g_state.lat_e7 / 1e7,
               g_state.lon_e7 / 1e7, g_state.sealed ? "sealed" : "sealing");
    if (f & EC_RESET_DET) {
        det_reset(&g_det);
        rc_log("crashd: back to NORMAL, detector reset");
    }
    uint32_t cd = ecall_countdown_s(&g_ec, now_ms());
    if ((f & EC_CHANGED) || cd != g_last_countdown || changed) {
        g_last_countdown = cd;
        notify_all();
    }
}

static void reply_status(rcvid_t rcvid, int32_t status)
{
    rc_reply_t r = {status};
    MsgReply(rcvid, EOK, &r, sizeof r);
}

static void handle_msg(rcvid_t rcvid, const struct _msg_info *info, const rc_rx_msg_t *m)
{
    switch (m->hdr.type) {
    case RC_MSG_SUBSCRIBE: {
        if (info->msglen < (ssize_t)sizeof m->sub) { MsgError(rcvid, EBADMSG); return; }
        int slot = -1;
        for (int i = 0; i < MAX_SUBS; i++)          /* same connection again: reuse its slot */
            if (g_subs[i].used && g_subs[i].scoid == info->scoid) slot = i;
        for (int i = 0; i < MAX_SUBS && slot == -1; i++)
            if (!g_subs[i].used) slot = i;
        if (slot == -1) { reply_status(rcvid, EAGAIN); return; }
        g_subs[slot] = (sub_t){.used = 1, .scoid = info->scoid, .role = m->hdr.role, .rcvid = rcvid, .ev = m->sub.ev};
        reply_status(rcvid, EOK);
        MsgDeliverEvent(rcvid, &g_subs[slot].ev);
        return;
    }
    case RC_MSG_GET_STATE:
        refresh_state();
        MsgReply(rcvid, EOK, &g_state, sizeof g_state);
        return;
    case RC_MSG_SEAL_DONE:
        if (info->msglen < (ssize_t)sizeof m->seal) { MsgError(rcvid, EBADMSG); return; }
        if (g_ec.state == EC_NORMAL || g_ec.state == EC_IMPACT || m->seal.crash_seq != g_state.crash_seq) {
            reply_status(rcvid, ESRCH);
            return;
        }
        memcpy(g_state.head, m->seal.head, sizeof g_state.head);
        memcpy(g_state.path, m->seal.path, sizeof g_state.path);
        g_state.path[sizeof g_state.path - 1] = '\0';
        g_state.sealed_records = m->seal.records;
        g_state.sealed = 1;
        reply_status(rcvid, EOK);
        rc_log("crashd: black box sealed: %u records, %s", m->seal.records, g_state.path);
        notify_all();
        return;
    case RC_MSG_CANCEL: {
        unsigned f = ecall_cancel(&g_ec, now_ms());
        reply_status(rcvid, f ? EOK : EINVAL);
        if (f) {
            rc_log("crashd: rider pressed I'M OK: CANCELLED");
            notify_all();
        }
        return;
    }
    default:
        MsgError(rcvid, ENOSYS);
    }
}

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "P:v")) != -1) {
        switch (opt) {
        case 'P': g_prio = rc_parse_int("crashd", optarg, 1, RC_PRIO_SUPERVISOR - 1, "priority"); break;
        case 'v': g_verbose = 1; break;
        default:
            fprintf(stderr, "usage: crashd [-P priority 1-%d] [-v]\n", RC_PRIO_SUPERVISOR - 1);
            return 2;
        }
    }
    g_cps = (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    det_init(&g_det, NULL);
    ecall_init(&g_ec, NULL);
    g_ec.cfg.confirmed_s = RC_ECALL_CONFIRMED_S;
    g_ec.cfg.borderline_s = RC_ECALL_BORDERLINE_S;
    g_state.sensor_lost = 1;
    g_state.sensor_age_ms = UINT32_MAX;
    g_health = rc_health_open();

    if (rc_log_start() == -1) rc_die("crashd", "logger");
    if (!(g_att = name_attach(NULL, RC_CRASHD_NAME, 0))) rc_die("crashd", "name_attach (already running?)");
    int prio_ok = rc_set_fifo(g_prio);
    pthread_setname_np(pthread_self(), "detect");

    int self = ConnectAttach(0, 0, g_att->chid, _NTO_SIDE_CHANNEL, 0);
    if (self == -1) rc_die("crashd", "ConnectAttach");
    struct sigevent tev;
    SIGEV_PULSE_INIT(&tev, self, g_prio, RC_PULSE_TICK, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &tev, &tid) == -1) rc_die("crashd", "timer_create");
    struct itimerspec its;
    memset(&its, 0, sizeof its);
    its.it_value.tv_sec = (time_t)(RC_TICK_MS / 1000u);
    its.it_value.tv_nsec = (long)(RC_TICK_MS % 1000u) * 1000000L;
    its.it_interval = its.it_value;
    if (timer_settime(tid, 0, &its, NULL) == -1) rc_die("crashd", "timer_settime");

    rc_log("crashd: name %s | detect thread %s %d | eCall %d s confirmed, %d s borderline | SENSOR LOST after %u ms",
           RC_CRASHD_NAME, prio_ok ? "SCHED_FIFO" : "default priority (not root?)", g_prio, RC_ECALL_CONFIRMED_S,
           RC_ECALL_BORDERLINE_S, RC_SENSOR_STALE_MS);
    ring_attach();

    for (;;) {
        rc_rx_msg_t m;
        struct _msg_info info;
        rcvid_t rcvid = MsgReceive(g_att->chid, &m, sizeof m, &info);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            rc_die("crashd", "MsgReceive");
        }
        if (rcvid == 0) {
            if (m.pulse.code == RC_PULSE_DATA_READY) process_ring();
            else if (m.pulse.code == RC_PULSE_TICK) tick();
            else if (m.pulse.code == _PULSE_CODE_DISCONNECT) {
                for (int i = 0; i < MAX_SUBS; i++)
                    if (g_subs[i].used && g_subs[i].scoid == m.pulse.scoid) g_subs[i].used = 0;
                ConnectDetach(m.pulse.scoid);
            }
            continue;
        }
        if (info.msglen < (ssize_t)sizeof m.type) { MsgError(rcvid, EBADMSG); continue; }   /* never read unsent bytes */
        if (m.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }            /* name_open() handshake */
        if (m.type > _IO_BASE && m.type <= _IO_MAX) { MsgError(rcvid, ENOSYS); continue; }
        if (info.msglen < (ssize_t)sizeof(rc_msg_hdr_t)) { MsgError(rcvid, EBADMSG); continue; }
        handle_msg(rcvid, &info, &m);
    }
}
