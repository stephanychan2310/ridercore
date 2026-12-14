/* step4_hog.c - CPU load at a LOW priority, to show what a real-time priority buys.
 *   ./step4_hog hog [seconds]   one spinning thread per CPU core at SCHED_RR 5 (default 10 s)
 *   ./step4_hog invert          priority-inversion demo: a priority-4 client asks the
 *                               server for 100 ms of work while the hog takes every core */
#include <sys/dispatch.h>
#include <time.h>

#include "common.h"

#define HOG_PRIO     5
#define CLIENT_PRIO  4                       /* below the hog: the classic inversion setup */
#define WORK_US      100000u                 /* the server's busy work for the invert request */
#define HOG_DELAY_MS 20u                     /* invert: hogs start just after the request is sent */
#define INVERT_HOG_S 3u

static _Atomic uint64_t g_until_us;
static unsigned         g_delay_ms;

static void *hog(void *arg)
{
    (void)arg;
    if (g_delay_ms) usleep(g_delay_ms * 1000u);         /* sleeping needs no CPU, so the client runs */
    volatile uint64_t spin = 0;
    while (now_us() < atomic_load(&g_until_us)) spin++;
    return NULL;
}

/* One hog thread per core, each created directly at SCHED_RR HOG_PRIO. */
static int start_hogs(unsigned seconds, unsigned delay_ms)
{
    int ncpu = _syspage_ptr->num_cpu;
    g_delay_ms = delay_ms;
    atomic_store(&g_until_us, now_us() + (uint64_t)(delay_ms + seconds * 1000u) * 1000u);
    pthread_attr_t a;
    struct sched_param sp = {.sched_priority = HOG_PRIO};
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_RR);
    pthread_attr_setschedparam(&a, &sp);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    for (int i = 0; i < ncpu; i++) {
        pthread_t t;
        int rc = pthread_create(&t, &a, hog, NULL);
        if (rc != 0) { fprintf(stderr, "pthread_create: %s\n", strerror(rc)); return -1; }
    }
    pthread_attr_destroy(&a);
    return ncpu;
}

static int run_hog(unsigned seconds)
{
    int n = start_hogs(seconds, 0);
    if (n < 0) return 1;
    printf("hog: %d threads at SCHED_RR %d, one per core, for %u s\n", n, HOG_PRIO, seconds);
    sleep(seconds + 1u);
    printf("hog: done\n");
    return 0;
}

static int run_invert(void)
{
    if (set_my_priority(SCHED_RR, CLIENT_PRIO) != 0) { fprintf(stderr, "cannot set SCHED_RR %d\n", CLIENT_PRIO); return 1; }
    int coid = name_open(DEMO_NAME, 0);
    if (coid == -1) { perror("name_open (is step2_resmgr running?)"); return 1; }

    if (start_hogs(INVERT_HOG_S, HOG_DELAY_MS) < 0) return 1;
    demo_req_t req = {.type = DEMO_MSG_PING, .seq = 1, .work_us = WORK_US};
    demo_reply_t r;
    if (MsgSend(coid, &req, sizeof req, &r, sizeof r) == -1) { perror("MsgSend"); return 1; }

    /* The server timed its own work. (Our own clock would mislead: at priority 4 this client
     * can't run again until the hogs finish, whatever the server did.) */
    unsigned ms = r.work_took_us / 1000u;
    printf("invert: a priority-%d client asked for %u ms of work; the server took %u ms to do it\n",
           CLIENT_PRIO, WORK_US / 1000u, ms);
    printf("invert: %s\n", ms < WORK_US / 1000u + 20u
           ? "the server kept its own priority, so the hog could not get in the way"
           : "the server ran at the client's priority, so the priority-5 hog stalled it");
    name_close(coid);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    need_root("step4_hog");
    if (argc >= 2 && !strcmp(argv[1], "hog")) {
        long s = argc >= 3 ? strtol(argv[2], NULL, 10) : 10;
        if (s < 1 || s > 60) { fprintf(stderr, "seconds: 1-60\n"); return 2; }
        return run_hog((unsigned)s);
    }
    if (argc >= 2 && !strcmp(argv[1], "invert")) return run_invert();
    fprintf(stderr, "usage: step4_hog hog [seconds] | invert\n");
    return 2;
}
