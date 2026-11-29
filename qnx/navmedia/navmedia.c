/* navmedia.c - stand-in for navigation + music: deliberately non-safety (SCHED_RR 5).
 * SIGUSR1 starts a 10 s CPU hog on every core at this same low priority, to show that
 * crash detection is unaffected. Killing it is harmless: supervisor restarts it.
 *   navmedia      (started by supervisor) */
#include <signal.h>
#include <stdatomic.h>
#include <sys/syspage.h>

#include "health.h"
#include "rcutil.h"

#define HOG_MS 10000u

static atomic_int       g_hog_req;
static _Atomic uint64_t g_hog_until_ms;

static void on_usr1(int sig) { (void)sig; atomic_store(&g_hog_req, 1); }

static void *hog_thread(void *arg)
{
    (void)arg;
    volatile uint64_t spin = 0;
    while (rc_now_ms() < atomic_load(&g_hog_until_ms)) spin++;
    return NULL;
}

int main(void)
{
    rc_health_t *h = rc_health_open();
    int prio_ok = rc_set_sched(SCHED_RR, RC_PRIO_NAVMEDIA);  
    int ncpu = _syspage_ptr->num_cpu;
    signal(SIGUSR1, on_usr1);
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("navmedia: %s %d | %d CPUs | SIGUSR1 = %u s CPU hog\n", prio_ok ? "SCHED_RR" : "default priority",
           RC_PRIO_NAVMEDIA, ncpu, HOG_MS / 1000u);

    for (;;) {
        rc_health_beat(h, RC_P_NAVMEDIA);
        if (atomic_exchange(&g_hog_req, 0)) {
            atomic_store(&g_hog_until_ms, rc_now_ms() + HOG_MS);
            for (int i = 0; i < ncpu; i++) {
                pthread_t t;
                if (pthread_create(&t, NULL, hog_thread, NULL) == 0) pthread_detach(t);
            }
            printf("navmedia: CPU hog on %d cores for %u s (priority %d)\n", ncpu, HOG_MS / 1000u, RC_PRIO_NAVMEDIA);
        }
        usleep(100000);                                      
    }
}
