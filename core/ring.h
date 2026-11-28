/* ring.h - lock-free single-writer ring of samples, safe in shared memory.
 * Readers keep their own cursor and must always use ring_get(): a per-slot seqlock
 * detects torn reads, and anything older than RING_SLOTS is reported as overrun. */
#ifndef RC_RING_H
#define RC_RING_H

#include <stdatomic.h>
#include <stdint.h>

#include "rider_proto.h"

#define RING_SLOTS 4096u                 /* 40.96 s at 100 Hz */
#define RING_MASK  (RING_SLOTS - 1u)
#define RING_MAGIC 0x474E4952u           /* "RING" */

_Static_assert((RING_SLOTS & RING_MASK) == 0, "power of two");
_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2, "64-bit atomics must be lock-free");

typedef struct {
    rider_sample_t s;
    uint64_t       rx_cycles;            /* receive timestamp (ClockCycles on QNX) */
    uint64_t       seq;
} ring_entry_t;

typedef struct {
    _Atomic uint64_t lock;               /* odd while being written */
    ring_entry_t     e;
} ring_slot_t;

typedef struct {
    uint32_t         magic;
    uint32_t         slots;
    _Atomic uint64_t write_seq;          /* entries published */
    ring_slot_t      slot[RING_SLOTS];
} ring_t;

typedef enum { RING_OK = 0, RING_EMPTY, RING_OVERRUN } ring_status_t;

void          ring_init(ring_t *r);
void          ring_recover(ring_t *r);   /* writer restarted: keep data, repair a half-written slot */
uint64_t      ring_push(ring_t *r, const rider_sample_t *s, uint64_t rx_cycles);
uint64_t      ring_head(const ring_t *r);
ring_status_t ring_get(const ring_t *r, uint64_t seq, ring_entry_t *out);
ring_status_t ring_copy(const ring_t *r, uint64_t first, uint32_t n, ring_entry_t *out);

#endif
