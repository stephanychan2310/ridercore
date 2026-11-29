/* ipc.h - RiderCore IPC contract: names, priorities, pulse codes, message structs.
 *
 * Rules:
 *  1. Send up, reply down: only ever MsgSend/name_open to a HIGHER-priority process,
 *     always with TimerTimeout(). Downward notifications are non-blocking pulses.
 *  2. Pulses that trigger crashd work are sent AT RC_PRIO_CRASHD. Client messages run at
 *     the client's priority, so their handlers are a struct copy + MsgReply only.
 *  3. Nothing non-safety runs at or above the shell's priority (10).
 *  4. Hung is not dead: every process heartbeats (health.h); supervisor restarts stalls. */
#ifndef RC_IPC_H
#define RC_IPC_H

#include <signal.h>
#include <stdint.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>

#define RC_SHM_RING     "/rider_ring"
#define RC_SHM_HEALTH   "/rider_health"
#define RC_SHM_SHOWN_AS "/dev/shmem"          /* display only - never pass to shm_open() */
#define RC_DEV_RIDER    "/dev/rider"
#define RC_CRASHD_NAME  "ridercore_crashd"    /* /dev/name/local/ridercore_crashd */

#define RC_PRIO_SUPERVISOR 55                 /* above crashd, so it can always rescue it */
#define RC_PRIO_CRASHD     50
#define RC_PRIO_SENSORD    45
#define RC_PRIO_RECORDER   40
#define RC_PRIO_SHELL      10
#define RC_PRIO_CLUSTERD    9                 /* SCHED_RR, below the shell */
#define RC_PRIO_NAVMEDIA    5                 /* SCHED_RR, non-safety load */

#define RC_DASH_PORT 8080
#define RC_WEB_DIR   "/data/ridercore/web"

#define RC_MSG_TIMEOUT_NS     (100ULL * 1000ULL * 1000ULL)
#define RC_TICK_MS            100u
#define RC_SENSOR_STALE_MS    200u
#define RC_ECALL_CONFIRMED_S  30
#define RC_ECALL_BORDERLINE_S 60              /* less certain: longer to press I'M OK */

#define RC_SEAL_PRE_SAMPLES  1000u            /* 10 s before impact */
#define RC_SEAL_POST_SAMPLES  500u            /*  5 s after */
#define RC_SEAL_WAIT_MS      8000u            /* then seal what exists */

/* Level-triggered: crashd only says STATE_CHANGED; subscribers then GET_STATE. A missed
 * pulse loses nothing, so a restarted subscriber catches up by itself. */
enum rc_pulse_code {
    RC_PULSE_DATA_READY = _PULSE_CODE_MINAVAIL + 1,   /* sensord -> crashd */
    RC_PULSE_TICK,                                    /* crashd's 10 Hz timer */
    RC_PULSE_STATE_CHANGED,                           /* crashd -> subscribers */
};
_Static_assert(RC_PULSE_STATE_CHANGED <= _PULSE_CODE_MAXAVAIL, "user pulse range");

/* name_attach() servers also receive QNX system messages, so ours start above _IO_MAX. */
enum rc_msg_type { RC_MSG_SUBSCRIBE = _IO_MAX + 1, RC_MSG_GET_STATE, RC_MSG_SEAL_DONE, RC_MSG_CANCEL };
enum rc_role { RC_ROLE_RECORDER = 1, RC_ROLE_MONITOR = 2 };

typedef struct {
    uint16_t type;
    uint16_t role;
    uint32_t reserved;
} rc_msg_hdr_t;

typedef struct {
    rc_msg_hdr_t    hdr;
    struct sigevent ev;
} rc_msg_subscribe_t;

typedef struct {
    rc_msg_hdr_t hdr;
    uint64_t     crash_seq;
    uint32_t     records;
    uint32_t     reserved;
    uint8_t      head[32];
    char         path[64];
} rc_msg_seal_done_t;

typedef struct {
    rc_msg_hdr_t hdr;
} rc_msg_simple_t;

enum rc_crash_state { RC_ST_NORMAL = 0, RC_ST_IMPACT, RC_ST_COUNTDOWN, RC_ST_DISPATCHED, RC_ST_CANCELLED };
enum rc_crash_kind  { RC_KIND_NONE = 0, RC_KIND_FALL, RC_KIND_COLLISION, RC_KIND_BORDERLINE };

typedef struct {
    int32_t  state, kind, countdown_s, severity;
    uint64_t crash_seq;                       /* ring seq of the impact sample, frozen at confirmation */
    uint64_t crash_ts_us;
    float    peak_g, pre_speed_mps, max_lean_deg;
    int32_t  lat_e7, lon_e7;
    uint32_t lat_p50_us, lat_p95_us, lat_p99_us, lat_max_us;
    uint32_t sensor_lost, sensor_age_ms;
    uint32_t sealed, sealed_records;
    uint8_t  head[32];
    char     path[64];
} rc_state_t;

typedef struct {
    int32_t status;
} rc_reply_t;

#endif
