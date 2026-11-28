#include "ring.h"

#include <string.h>

void ring_init(ring_t *r)
{
    memset(r, 0, sizeof *r);
    r->magic = RING_MAGIC;
    r->slots = RING_SLOTS;
    for (uint32_t i = 0; i < RING_SLOTS; i++)
        atomic_store_explicit(&r->slot[i].lock, 0, memory_order_relaxed);
    atomic_store_explicit(&r->write_seq, 0, memory_order_release);
}

/* A writer that died mid-push leaves the slot of seq = write_seq odd and possibly torn.
 * ring_get() can't reach it (that index still holds seq - RING_SLOTS, which counts as
 * overrun) and the next push overwrites it, so making the lock even is enough. */
void ring_recover(ring_t *r)
{
    for (uint32_t i = 0; i < RING_SLOTS; i++) {
        uint64_t v = atomic_load_explicit(&r->slot[i].lock, memory_order_relaxed);
        if (v & 1u) atomic_store_explicit(&r->slot[i].lock, v + 1, memory_order_release);
    }
}

uint64_t ring_push(ring_t *r, const rider_sample_t *s, uint64_t rx_cycles)
{
    uint64_t seq = atomic_load_explicit(&r->write_seq, memory_order_relaxed);
    ring_slot_t *sl = &r->slot[seq & RING_MASK];
    uint64_t v = atomic_load_explicit(&sl->lock, memory_order_relaxed);
    atomic_store_explicit(&sl->lock, v + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    sl->e.s = *s;
    sl->e.rx_cycles = rx_cycles;
    sl->e.seq = seq;
    atomic_store_explicit(&sl->lock, v + 2, memory_order_release);
    atomic_store_explicit(&r->write_seq, seq + 1, memory_order_release);
    return seq;
}

uint64_t ring_head(const ring_t *r)
{
    return atomic_load_explicit(&r->write_seq, memory_order_acquire);
}

ring_status_t ring_get(const ring_t *r, uint64_t seq, ring_entry_t *out)
{
    for (int attempt = 0; attempt < 4; attempt++) {
        uint64_t head = atomic_load_explicit(&r->write_seq, memory_order_acquire);
        if (seq >= head) return RING_EMPTY;
        if (head - seq >= RING_SLOTS) return RING_OVERRUN;
        const ring_slot_t *sl = &r->slot[seq & RING_MASK];
        uint64_t v1 = atomic_load_explicit(&sl->lock, memory_order_acquire);
        if (v1 & 1u) continue;
        memcpy(out, &sl->e, sizeof *out);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&sl->lock, memory_order_relaxed) != v1) continue;
        return out->seq == seq ? RING_OK : RING_OVERRUN;
    }
    return RING_OVERRUN;
}

ring_status_t ring_copy(const ring_t *r, uint64_t first, uint32_t n, ring_entry_t *out)
{
    for (uint32_t i = 0; i < n; i++) {
        ring_status_t st = ring_get(r, first + i, &out[i]);
        if (st != RING_OK) return st;
    }
    return RING_OK;
}
