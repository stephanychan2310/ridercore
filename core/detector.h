/* detector.h - rule-based crash detector, one call per 100 Hz sample.
 *
 *   NORMAL -> IMPACT      |a| >= impact_g while moving
 *   NORMAL -> (DROP)      hard jolt while stopped and lying over: parking drop, no alarm
 *   IMPACT -> NORMAL      rider rides on (pothole, hump) or timeout
 *   IMPACT -> CONFIRMED   still afterwards and either down (FALL) or an upright hard stop
 *                         with a >= 2 g longitudinal IMU spike (COLLISION)
 *   IMPACT -> BORDERLINE  still afterwards but less certain
 * CONFIRMED / BORDERLINE hold until det_reset(). Never reads sample flags. */
#ifndef RC_DETECTOR_H
#define RC_DETECTOR_H

#include <stdint.h>
#include "rider_proto.h"

typedef struct {
    float    impact_g, moving_mps, down_lean_deg, borderline_lean_deg, borderline_g;
    float    still_max_dev_g, still_max_gyro_dps, still_max_speed_mps, rideaway_frac;
    uint32_t still_us, settle_us, rideaway_us, timeout_us, drop_quiet_us, rehit_gap_us;
    float    collision_min_speed_mps, collision_stop_frac, collision_min_decel_g;
    uint32_t collision_stop_us, borderline_stop_us;
} det_config_t;

typedef enum { DET_NORMAL = 0, DET_IMPACT, DET_CONFIRMED, DET_BORDERLINE } det_state_t;

typedef enum {
    DET_EV_NONE = 0, DET_EV_IMPACT, DET_EV_CONFIRMED, DET_EV_BORDERLINE, DET_EV_CLEARED, DET_EV_DROP
} det_event_t;

typedef enum { DET_KIND_NONE = 0, DET_KIND_FALL, DET_KIND_COLLISION, DET_KIND_BORDERLINE } det_kind_t;

typedef struct {
    uint64_t   impact_seq, impact_ts_us, confirm_ts_us, stop_ts_us;
    float      min_ax_g, peak_g, pre_speed_mps, min_speed_mps, max_lean_deg, peak_gyro_dps;
    det_kind_t kind;
    uint8_t    severity;                /* 1..3 */
} det_crash_t;

#define DET_HIST 50u                    /* 0.5 s of pre-impact speed */

typedef struct {
    det_config_t cfg;
    det_state_t  state;
    det_crash_t  crash;
    float        amag_ema;
    float        speed_hist[DET_HIST];
    uint32_t     hist_pos, hist_n;
    int          still_active;
    uint64_t     still_since_us, quiet_until_us;
    uint64_t     samples, impacts, drops, cleared;
} detector_t;

void        det_default_config(det_config_t *c);
void        det_init(detector_t *d, const det_config_t *cfg);   /* cfg NULL = defaults */
void        det_reset(detector_t *d);
det_event_t det_step(detector_t *d, const rider_sample_t *s, uint64_t seq);
const char *det_event_str(det_event_t e);
const char *det_state_str(det_state_t s);

#endif
