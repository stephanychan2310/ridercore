/* rcctl.c - command-line client for crashd.
 *   rcctl state | watch | cancel   (cancel = the rider's "I'M OK") */
#include <inttypes.h>
#include <sys/dispatch.h>

#include "rcutil.h"

static int get_state(int coid, rc_state_t *st)
{
    rc_msg_simple_t m = {{.type = RC_MSG_GET_STATE}};
    return rc_send_timed(coid, &m, sizeof m, st, sizeof *st);
}

static void print_state(const rc_state_t *s)
{
    static const char *states[] = {"NORMAL", "IMPACT", "COUNTDOWN", "DISPATCHED", "CANCELLED"};
    static const char *kinds[] = {"-", "fall", "upright collision", "borderline"};
    printf("state %-10s", (unsigned)s->state <= RC_ST_CANCELLED ? states[s->state] : "?");
    if (s->state == RC_ST_COUNTDOWN) printf("  %2d s to dispatch (I'M OK: rcctl cancel)", s->countdown_s);
    if (s->sensor_lost) printf("  ** SENSOR LOST **");
    printf("\n");
    if (s->state >= RC_ST_COUNTDOWN) {
        printf("  crash   %s  severity %d  peak %.1f g  speed %.0f km/h  lean %.0f deg  crash_seq %" PRIu64 "\n",
            (unsigned)s->kind <= RC_KIND_BORDERLINE ? kinds[s->kind] : "?", s->severity, (double)s->peak_g,
            (double)s->pre_speed_mps * 3.6, (double)s->max_lean_deg, s->crash_seq);
        if (s->sealed) {
            printf("  black box sealed: %u records, %s, anchor ", s->sealed_records, s->path);
            for (int i = 0; i < 8; i++) printf("%02x", s->head[i]);
            printf("...\n");
        } else {
            printf("  black box: waiting for recorder\n");
        }
    }
    printf("  latency (QNX receive -> decision): p50 %u us  p95 %u us  p99 %u us  max %u us\n",
        s->lat_p50_us, s->lat_p95_us, s->lat_p99_us, s->lat_max_us);
    if (s->sensor_age_ms == UINT32_MAX) printf("  newest sample: none yet\n");
    else if (s->sensor_age_ms > 60000u) printf("  newest sample: %u s old\n", s->sensor_age_ms / 1000u);
    else printf("  newest sample: %u ms old\n", s->sensor_age_ms);
    fflush(stdout);
}

static int connect_crashd(void)
{
    int coid = name_open(RC_CRASHD_NAME, 0);
    if (coid == -1) fprintf(stderr, "rcctl: crashd not running (%s)\n", strerror(errno));
    return coid;
}

static int cmd_state(void)
{
    int coid = connect_crashd();
    rc_state_t s;
    if (coid == -1) return 1;
    if (get_state(coid, &s) == -1) { perror("rcctl"); return 1; }
    print_state(&s);
    return 0;
}

static int cmd_cancel(void)
{
    int coid = connect_crashd();
    rc_msg_simple_t m = {{.type = RC_MSG_CANCEL}};
    rc_reply_t r = {0};
    if (coid == -1) return 1;
    if (rc_send_timed(coid, &m, sizeof m, &r, sizeof r) == -1) { perror("rcctl"); return 1; }
    printf(r.status == EOK ? "I'M OK sent: eCall cancelled\n" : "nothing to cancel\n");
    return 0;
}

static int cmd_watch(void)
{
    int chid = ChannelCreate(0);
    int self = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (chid == -1 || self == -1) { perror("rcctl"); return 1; }
    for (;;) {
        int coid;
        while ((coid = name_open(RC_CRASHD_NAME, 0)) == -1) {
            fprintf(stderr, "rcctl: waiting for crashd...\n");
            sleep(1);
        }
        rc_msg_subscribe_t sm;
        memset(&sm, 0, sizeof sm);
        sm.hdr.type = RC_MSG_SUBSCRIBE;
        sm.hdr.role = RC_ROLE_MONITOR;
        SIGEV_PULSE_INIT(&sm.ev, self, SIGEV_PULSE_PRIO_INHERIT, RC_PULSE_STATE_CHANGED, 0);
        rc_reply_t r = {0};
        if (rc_send_timed(coid, &sm, sizeof sm, &r, sizeof r) == -1 || r.status != EOK) {
            name_close(coid);
            sleep(1);
            continue;
        }
        printf("rcctl: watching crashd (Ctrl+C to stop)\n");
        int last_state = -1, last_cd = -1, last_lost = -1, last_sealed = -1;
        for (;;) {
            struct _pulse p;
            uint64_t timeout = 2000000000ULL;
            TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &timeout, NULL);
            (void)MsgReceivePulse(chid, &p, sizeof p, NULL);
            rc_state_t s;
            if (get_state(coid, &s) == -1) {
                fprintf(stderr, "rcctl: lost crashd, reconnecting\n");
                break;
            }
            if (s.state != last_state || s.countdown_s != last_cd || (int)s.sensor_lost != last_lost ||
                (int)s.sealed != last_sealed) {
                print_state(&s);
                last_state = s.state;
                last_cd = s.countdown_s;
                last_lost = (int)s.sensor_lost;
                last_sealed = (int)s.sealed;
            }
        }
        name_close(coid);
    }
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "state";
    if (!strcmp(cmd, "state")) return cmd_state();
    if (!strcmp(cmd, "watch")) return cmd_watch();
    if (!strcmp(cmd, "cancel")) return cmd_cancel();
    fprintf(stderr, "usage: rcctl [state | watch | cancel]\n");
    return 2;
}
