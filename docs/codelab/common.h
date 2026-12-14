/* common.h - shared by every codelab step: the service name, the message format,
 * the heartbeat page, and two small helpers. */
#ifndef CODELAB_COMMON_H
#define CODELAB_COMMON_H

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <unistd.h>

#define DEMO_NAME    "codelab_demo"           /* appears as /dev/name/local/codelab_demo */
#define DEMO_DEV     "/dev/demo"
#define DEMO_HEALTH  "/demo_health"           /* shared memory, shown as /dev/shmem/demo_health */

/* name_attach() servers also receive QNX's own messages (_IO_CONNECT and the rest of the
 * _IO_* range), so a custom message type must start above _IO_MAX. */
#define DEMO_MSG_PING (_IO_MAX + 1)

typedef struct {
    uint16_t type;            /* DEMO_MSG_PING */
    uint16_t reserved;
    uint32_t seq;
    uint32_t work_us;         /* step 4: busy work the server does before replying */
} demo_req_t;

typedef struct {
    uint32_t seq;
    int32_t  server_pid;      /* changes when the watchdog restarts the server */
    uint64_t served;          /* requests this server process has answered */
    uint32_t work_took_us;    /* step 4: how long the busy work really took, wall clock */
    uint32_t reserved;
} demo_reply_t;

/* Heartbeat page shared between the watchdog (step 3) and the server (step 2). */
typedef struct {
    _Atomic uint64_t beat;    /* the server adds 1 on every 10 ms tick */
    _Atomic int32_t  pid;
} demo_health_t;

static inline double cycles_per_us(void)
{
    return (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec / 1e6;
}

static inline uint64_t now_us(void)
{
    static double cpu;
    if (cpu == 0.0) cpu = cycles_per_us();
    return (uint64_t)((double)ClockCycles() / cpu);
}

/* Real-time priorities, attaching names and /dev entries all need root on QNX 8.0. */
static inline void need_root(const char *prog)
{
    if (geteuid() != 0) {
        fprintf(stderr, "%s: run as root (type su first)\n", prog);
        exit(1);
    }
}

/* policy SCHED_FIFO or SCHED_RR; returns 0 on success. */
static inline int set_my_priority(int policy, int prio)
{
    struct sched_param sp = {.sched_priority = prio};
    return pthread_setschedparam(pthread_self(), policy, &sp);
}

#endif
