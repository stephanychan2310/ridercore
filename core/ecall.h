/* ecall.h - eCall state machine (times in ms, caller's monotonic clock).
 *   NORMAL -> IMPACT -> NORMAL                     impact candidate cleared
 *   NORMAL/IMPACT -> COUNTDOWN                     CONFIRMED (confirmed_s) / BORDERLINE (borderline_s)
 *   COUNTDOWN -> DISPATCHED                        no "I'M OK" in time
 *   COUNTDOWN/DISPATCHED -> CANCELLED -> NORMAL    rider pressed I'M OK
 * One crash at a time: detections during COUNTDOWN/DISPATCHED/CANCELLED are ignored. */
#ifndef RC_ECALL_H
#define RC_ECALL_H

#include <stdint.h>
#include "detector.h"

typedef enum { EC_NORMAL = 0, EC_IMPACT, EC_COUNTDOWN, EC_DISPATCHED, EC_CANCELLED } ecall_state_t;

#define EC_CHANGED   1u   /* publish new state */
#define EC_FREEZE    2u   /* crash accepted: freeze crash data */
#define EC_DISPATCH  4u   /* send the dispatch alert */
#define EC_RESET_DET 8u   /* back to NORMAL: call det_reset() */

typedef struct {
    uint32_t confirmed_s, borderline_s, cancel_hold_ms;
} ecall_config_t;

typedef struct {
    ecall_config_t cfg;
    ecall_state_t  state;
    det_kind_t     kind;
    uint64_t       deadline_ms, hold_until_ms;
} ecall_t;

void        ecall_default_config(ecall_config_t *c);
void        ecall_init(ecall_t *e, const ecall_config_t *cfg);
unsigned    ecall_on_detector(ecall_t *e, det_event_t ev, det_kind_t kind, uint64_t now_ms);
unsigned    ecall_tick(ecall_t *e, uint64_t now_ms);
unsigned    ecall_cancel(ecall_t *e, uint64_t now_ms);
uint32_t    ecall_countdown_s(const ecall_t *e, uint64_t now_ms);
const char *ecall_state_str(ecall_state_t s);

#endif
