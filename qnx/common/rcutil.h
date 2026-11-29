/* rcutil.h - small helpers shared by the RiderCore QNX programs. */
#ifndef RC_UTIL_H
#define RC_UTIL_H

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ipc.h"
#include "ring.h"

static inline uint64_t rc_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static inline void rc_die(const char *prog, const char *what)
{
    fprintf(stderr, "%s: %s: %s\n", prog, what, strerror(errno));
    exit(1);
}

static inline int rc_parse_int(const char *prog, const char *s, long lo, long hi, const char *what)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || end == s || *end != '\0' || v < lo || v > hi) {
        fprintf(stderr, "%s: %s must be %ld..%ld (got '%s')\n", prog, what, lo, hi, s);
        exit(2);
    }
    return (int)v;
}

/* Current thread -> policy/prio. Returns 1 on success (needs root). */
static inline int rc_set_sched(int policy, int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    return pthread_setschedparam(pthread_self(), policy, &sp) == 0;
}

static inline int rc_set_fifo(int prio) { return rc_set_sched(SCHED_FIFO, prio); }

/* Map sensord's ring read-only. NULL if it doesn't exist yet. */
static inline const ring_t *rc_ring_open_ro(void)
{
    int fd = shm_open(RC_SHM_RING, O_RDONLY, 0);
    if (fd == -1) return NULL;
    struct stat st;
    if (fstat(fd, &st) == -1 || st.st_size < (off_t)sizeof(ring_t)) {
        close(fd);
        return NULL;
    }
    const ring_t *r = mmap(NULL, sizeof(ring_t), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (r == MAP_FAILED) return NULL;
    if (r->magic != RING_MAGIC || r->slots != RING_SLOTS) {
        munmap((void *)r, sizeof(ring_t));
        return NULL;
    }
    return r;
}

/* MsgSend that can't hang: send + reply must finish within RC_MSG_TIMEOUT_NS. */
static inline int rc_send_timed(int coid, const void *msg, size_t mlen, void *reply, size_t rlen)
{
    uint64_t timeout = RC_MSG_TIMEOUT_NS;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &timeout, NULL);
    return (int)MsgSend(coid, msg, mlen, reply, rlen);
}

/* Non-blocking logging for FIFO threads: lines go through a pipe to a low-priority
 * thread; if it falls behind, lines are dropped rather than waited for.
 * Call rc_log_start() before raising the calling thread's priority. */
static int rc_logfd = -1;

static inline void rc_log(const char *fmt, ...)
{
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n <= 0 || rc_logfd == -1) return;
    if ((size_t)n > sizeof buf - 2) n = (int)sizeof buf - 2;
    buf[n++] = '\n';
    (void)!write(rc_logfd, buf, (size_t)n);
}

static inline void *rc_logger_thread(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char buf[1024];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) {
            fwrite(buf, 1, (size_t)n, stdout);
            fflush(stdout);
        } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
            usleep(100000);
        }
    }
    return NULL;
}

static inline int rc_log_start(void)
{
    int pfd[2];
    pthread_t t;
    if (pipe(pfd) == -1) return -1;
    fcntl(pfd[1], F_SETFL, fcntl(pfd[1], F_GETFL) | O_NONBLOCK);
    rc_logfd = pfd[1];
    if (pthread_create(&t, NULL, rc_logger_thread, (void *)(intptr_t)pfd[0]) != 0) return -1;
    pthread_setname_np(t, "logger");
    return 0;
}

#endif
