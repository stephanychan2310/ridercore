/* health.h - heartbeat page. Each process bumps its counter at least every
 * RC_HEALTH_BEAT_MS, even when idle (blocking calls carry timeouts); supervisor
 * restarts any process whose counter stalls for RC_HEALTH_STALL_MS. */
#ifndef RC_HEALTH_H
#define RC_HEALTH_H

#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ipc.h"

enum rc_proc { RC_P_SENSORD = 0, RC_P_CRASHD, RC_P_RECORDER, RC_P_CLUSTERD, RC_P_NAVMEDIA, RC_P_COUNT };

#define RC_HEALTH_MAGIC    0x48544C48u /* "HLTH" in memory */
#define RC_HEALTH_BEAT_MS  100u
#define RC_HEALTH_STALL_MS 1000u

typedef struct {
    uint32_t         magic, count;
    _Atomic uint64_t beat[RC_P_COUNT];
    _Atomic int32_t  pid[RC_P_COUNT];
} rc_health_t;

/* 0644: all RiderCore processes run as root. */
static inline rc_health_t *rc_health_open(void)
{
    int fd = shm_open(RC_SHM_HEALTH, O_RDWR | O_CREAT, 0644);
    if (fd == -1) return NULL;
    struct stat st;
    if (fstat(fd, &st) == -1 ||
        (st.st_size < (off_t)sizeof(rc_health_t) && ftruncate(fd, (off_t)sizeof(rc_health_t)) == -1)) {
        close(fd);
        return NULL;
    }
    rc_health_t *h = mmap(NULL, sizeof *h, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (h == MAP_FAILED) return NULL;
    if (h->magic != RC_HEALTH_MAGIC) {
        h->count = RC_P_COUNT;
        h->magic = RC_HEALTH_MAGIC;
    }
    return h;
}

static inline void rc_health_beat(rc_health_t *h, enum rc_proc p)
{
    if (h) atomic_fetch_add_explicit(&h->beat[p], 1, memory_order_relaxed);
}

#endif
