#include "detector.h"
#include <math.h>
#include <string.h>

void det_default_config(det_config_t *c)
{
    c->impact_g                = 4.0f;
    c->moving_mps              = 3.0f;      /* ~11 km/h */
    c->down_lean_deg           = 60.0f;
    c->borderline_lean_deg     = 35.0f;
    c->borderline_g            = 8.0f;
    c->still_max_dev_g         = 0.35f;     /* tolerates sensor bias + noise */
    c->still_max_gyro_dps      = 25.0f;
    c->still_max_speed_mps     = 0.8f;
    c->rideaway_frac           = 0.5f;
    c->still_us                = 1000000u;
    c->settle_us               = 300000u;
    c->rideaway_us             = 800000u;
    c->timeout_us              = 8000000u;
    c->drop_quiet_us           = 2000000u;
    c->rehit_gap_us            = 150000u;
    c->collision_min_speed_mps = 6.1f;      /* 22 km/h: 1 g braking needs ~0.5 s to stop */
    c->collision_stop_frac     = 0.2f;
    c->collision_min_decel_g   = 2.0f;      /* twice what brakes can do */
    c->collision_stop_us       = 300000u;
    c->borderline_stop_us      = 500000u;
}

void det_init(detector_t *d, const det_config_t *cfg)
{
    memset(d, 0, sizeof *d);
    if (cfg) d->cfg = *cfg;
    else det_default_config(&d->cfg);
    d->state = DET_NORMAL;
    d->amag_ema = 1.0f;
}

void det_reset(detector_t *d)
{
    d->state = DET_NORMAL;
    d->still_active = 0;
    d->hist_n = 0;
    d->hist_pos = 0;
    memset(&d->crash, 0, sizeof d->crash);
}

static float hist_max(const detector_t *d)
{
    float m = 0.0f;
    for (uint32_t i = 0; i < d->hist_n; i++)
        if (d->speed_hist[i] > m) m = d->speed_hist[i];
    return m;
}

static uint8_t severity(float peak_g, float pre_speed_mps)
{
    if (pre_speed_mps > 15.0f || peak_g > 12.0f) return 3;
    if (pre_speed_mps > 8.0f || peak_g > 8.0f) return 2;
    return 1;
}

static void start_impact(detector_t *d, const rider_sample_t *s, uint64_t seq, float amag, float gmag, float lean, float pre)
{
    det_crash_t *k = &d->crash;
    memset(k, 0, sizeof *k);
    k->impact_seq = seq;
    k->impact_ts_us = s->sim_ts_us;
    k->peak_g = amag;
    k->pre_speed_mps = pre;
    k->min_speed_mps = s->speed_mps;
    k->max_lean_deg = lean;
    k->peak_gyro_dps = gmag;
    k->min_ax_g = s->ax;
    d->still_active = 0;
    d->impacts++;
    d->state = DET_IMPACT;
}

static void push_hist(detector_t *d, float speed)
{
    d->speed_hist[d->hist_pos] = speed;
    d->hist_pos = (d->hist_pos + 1u) % DET_HIST;
    if (d->hist_n < DET_HIST) d->hist_n++;
}

static det_event_t clear(detector_t *d, float speed)
{
    d->state = DET_NORMAL;
    d->cleared++;
    push_hist(d, speed);
    return DET_EV_CLEARED;
}

det_event_t det_step(detector_t *d, const rider_sample_t *s, uint64_t seq)
{
    const det_config_t *c = &d->cfg;
    const float amag  = sqrtf(s->ax * s->ax + s->ay * s->ay + s->az * s->az);
    const float gmag  = sqrtf(s->gx * s->gx + s->gy * s->gy + s->gz * s->gz);
    const float lean  = fabsf(s->lean_deg);
    const float speed = s->speed_mps;
    const uint64_t ts = s->sim_ts_us;
    det_event_t ev = DET_EV_NONE;

    d->samples++;
    d->amag_ema += 0.2f * (amag - d->amag_ema);

    if (d->state == DET_NORMAL) {
        if (amag >= c->impact_g && ts >= d->quiet_until_us) {
            const float pre = d->hist_n ? hist_max(d) : speed;
            if (pre >= c->moving_mps) {
                start_impact(d, s, seq, amag, gmag, lean, pre);
                ev = DET_EV_IMPACT;
            } else if (lean >= c->down_lean_deg) {      /* stopped bike fell over */
                d->quiet_until_us = ts + c->drop_quiet_us;
                d->drops++;
                ev = DET_EV_DROP;
            }                                            /* else: slow speed hump, ignore */
        }
    } else if (d->state == DET_IMPACT) {
        det_crash_t *k = &d->crash;
        if (amag >= c->impact_g && ts > k->impact_ts_us + c->rehit_gap_us) {
            k->impact_seq = seq;                         /* a new hit: time from the latest one */
            k->impact_ts_us = ts;
            k->stop_ts_us = 0;
            d->still_active = 0;
        }

        const uint64_t dt = ts > k->impact_ts_us ? ts - k->impact_ts_us : 0;
        if (amag > k->peak_g) k->peak_g = amag;
        if (gmag > k->peak_gyro_dps) k->peak_gyro_dps = gmag;
        if (lean > k->max_lean_deg) k->max_lean_deg = lean;
        if (speed < k->min_speed_mps) k->min_speed_mps = speed;
        if (s->ax < k->min_ax_g) k->min_ax_g = s->ax;
        if (k->stop_ts_us == 0 && speed <= c->collision_stop_frac * k->pre_speed_mps) k->stop_ts_us = ts;

        if (dt >= c->rideaway_us && speed > c->rideaway_frac * k->pre_speed_mps && k->max_lean_deg < c->down_lean_deg) return clear(d, speed);                             /* rider rode on */
        if (dt >= c->timeout_us) return clear(d, speed);
        if (dt < c->settle_us) return ev;

        const int still = fabsf(d->amag_ema - 1.0f) <= c->still_max_dev_g && gmag <= c->still_max_gyro_dps && speed <= c->still_max_speed_mps;
        if (!still) {
            d->still_active = 0;
            return ev;
        }
        if (!d->still_active) {
            d->still_active = 1;
            d->still_since_us = ts;
        }
        if (ts - d->still_since_us < c->still_us) return ev;

        k->confirm_ts_us = ts;
        k->severity = severity(k->peak_g, k->pre_speed_mps);
        const uint64_t stop_dt = k->stop_ts_us == 0 ? UINT64_MAX : (k->stop_ts_us > k->impact_ts_us ? k->stop_ts_us - k->impact_ts_us : 0);
        const int imu_decel = k->min_ax_g <= -c->collision_min_decel_g;
        const int collision = imu_decel && k->pre_speed_mps >= c->collision_min_speed_mps && stop_dt <= c->collision_stop_us;
        const int hard_stop = imu_decel && stop_dt <= c->borderline_stop_us;

        if (k->max_lean_deg >= c->down_lean_deg || collision) {
            k->kind = collision && k->max_lean_deg < c->down_lean_deg ? DET_KIND_COLLISION : DET_KIND_FALL;
            d->state = DET_CONFIRMED;
            ev = DET_EV_CONFIRMED;
        } else if (k->max_lean_deg >= c->borderline_lean_deg || k->peak_g >= c->borderline_g || hard_stop) {
            k->kind = DET_KIND_BORDERLINE;
            d->state = DET_BORDERLINE;
            ev = DET_EV_BORDERLINE;
        } else {
            return clear(d, speed);                             /* hit something, stopped upright */
        }
        return ev;
    }

    if (d->state == DET_NORMAL) push_hist(d, speed);
    return ev;
}

const char *det_event_str(det_event_t e)
{
    static const char *n[] = {"NONE", "IMPACT", "CONFIRMED", "BORDERLINE", "CLEARED", "DROP"};
    return (unsigned)e < 6 ? n[e] : "?";
}

const char *det_state_str(det_state_t s)
{
    static const char *n[] = {"NORMAL", "IMPACT", "CONFIRMED", "BORDERLINE"};
    return (unsigned)s < 4 ? n[s] : "?";
}
