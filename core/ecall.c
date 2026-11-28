#include "ecall.h"
#include <string.h>

void ecall_default_config(ecall_config_t *c)
{
    c->confirmed_s = 30;
    c->borderline_s = 60;
    c->cancel_hold_ms = 5000;
}

void ecall_init(ecall_t *e, const ecall_config_t *cfg)
{
    memset(e, 0, sizeof *e);
    if (cfg) e->cfg = *cfg;
    else ecall_default_config(&e->cfg);
}

unsigned ecall_on_detector(ecall_t *e, det_event_t ev, det_kind_t kind, uint64_t now_ms)
{
    if (ev == DET_EV_IMPACT && e->state == EC_NORMAL) {
        e->state = EC_IMPACT;
        return EC_CHANGED;
    }
    if (ev == DET_EV_CLEARED && e->state == EC_IMPACT) {
        e->state = EC_NORMAL;
        return EC_CHANGED;
    }
    if ((ev == DET_EV_CONFIRMED || ev == DET_EV_BORDERLINE) &&
        (e->state == EC_NORMAL || e->state == EC_IMPACT)) {
        uint32_t s = ev == DET_EV_CONFIRMED ? e->cfg.confirmed_s : e->cfg.borderline_s;
        e->kind = kind;
        e->deadline_ms = now_ms + (uint64_t)s * 1000u;
        e->state = EC_COUNTDOWN;
        return EC_CHANGED | EC_FREEZE;
    }
    return 0;
}

unsigned ecall_tick(ecall_t *e, uint64_t now_ms)
{
    if (e->state == EC_COUNTDOWN && now_ms >= e->deadline_ms) {
        e->state = EC_DISPATCHED;
        return EC_CHANGED | EC_DISPATCH;
    }
    if (e->state == EC_CANCELLED && now_ms >= e->hold_until_ms) {
        e->state = EC_NORMAL;
        e->kind = DET_KIND_NONE;
        return EC_CHANGED | EC_RESET_DET;
    }
    return 0;
}

unsigned ecall_cancel(ecall_t *e, uint64_t now_ms)
{
    if (e->state != EC_COUNTDOWN && e->state != EC_DISPATCHED) return 0;
    e->state = EC_CANCELLED;
    e->hold_until_ms = now_ms + e->cfg.cancel_hold_ms;
    return EC_CHANGED;
}

uint32_t ecall_countdown_s(const ecall_t *e, uint64_t now_ms)
{
    if (e->state != EC_COUNTDOWN || now_ms >= e->deadline_ms) return 0;
    return (uint32_t)((e->deadline_ms - now_ms + 999u) / 1000u);
}

const char *ecall_state_str(ecall_state_t s)
{
    static const char *n[] = {"NORMAL", "IMPACT", "COUNTDOWN", "DISPATCHED", "CANCELLED"};
    return (unsigned)s < 5 ? n[s] : "?";
}
