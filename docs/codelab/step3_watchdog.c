/* step3_watchdog.c - start the server, and bring it back when it dies or hangs.
 *   ./step3_watchdog ./step2_resmgr [server args...]
 * Dead:  the kernel sends SIGCHLD at once, so a restart takes milliseconds.
 * Hung:  a stopped or stuck server still exists, so we notice the heartbeat stop
 *        changing, wait STALL_MS to be sure, then SIGKILL it and restart. */
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

#include "common.h"

#define WATCHDOG_PRIO 30                     /* above the server, so it can always step in */
#define STALL_MS      1000u
#define CHECK_MS      100u

static demo_health_t *g_h;
static char         **g_argv;
static pid_t          g_pid = -1;
static uint64_t       g_down_ms;             /* when the server went down; 0 = it's up */
static uint64_t       g_last_beat, g_beat_changed_ms;

static uint64_t now_ms(void) { return now_us() / 1000u; }

static void spawn_server(void)
{
    posix_spawnattr_t attr;
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigmask(&attr, &none);      /* we block signals; the server must not inherit that */
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK);
    int rc = posix_spawn(&g_pid, g_argv[0], NULL, &attr, g_argv, environ);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) { fprintf(stderr, "watchdog: cannot start %s: %s\n", g_argv[0], strerror(rc)); g_pid = -1; return; }
    g_last_beat = atomic_load(&g_h->beat);
    g_beat_changed_ms = now_ms();
    printf("watchdog: started %s as pid %d\n", g_argv[0], (int)g_pid);
}

static void stop_and_clean(int sig)
{
    printf("watchdog: %s, stopping the server and removing %s\n", sig == SIGINT ? "Ctrl+C" : "SIGTERM", DEMO_HEALTH);
    if (g_pid > 0) { kill(g_pid, SIGKILL); waitpid(g_pid, NULL, 0); }
    shm_unlink(DEMO_HEALTH);
    exit(0);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    need_root("step3_watchdog");
    if (argc < 2) { fprintf(stderr, "usage: step3_watchdog ./step2_resmgr [args...]\n"); return 2; }
    g_argv = argv + 1;

    /* A fresh heartbeat page, root-only: unlink first, because shm_open() never changes the
     * mode of an object that already exists. */
    shm_unlink(DEMO_HEALTH);
    int fd = shm_open(DEMO_HEALTH, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd == -1 || ftruncate(fd, sizeof *g_h) == -1) { perror("shm_open " DEMO_HEALTH); return 1; }
    g_h = mmap(NULL, sizeof *g_h, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (g_h == MAP_FAILED) { perror("mmap"); return 1; }

    if (set_my_priority(SCHED_FIFO, WATCHDOG_PRIO) != 0) fprintf(stderr, "watchdog: cannot set SCHED_FIFO %d\n", WATCHDOG_PRIO);

    /* Take SIGCHLD, SIGINT and SIGTERM synchronously with sigtimedwait() instead of handlers. */
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGCHLD);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    sigprocmask(SIG_BLOCK, &set, NULL);

    spawn_server();
    for (;;) {
        /* Check every 100 ms; every 5 ms while waiting for a restarted server's first beat. */
        struct timespec tick = {0, (g_down_ms ? 5L : (long)CHECK_MS) * 1000000L};
        int sig = sigtimedwait(&set, NULL, &tick);
        uint64_t now = now_ms();
        if (sig == SIGINT || sig == SIGTERM) stop_and_clean(sig);

        if (sig == SIGCHLD) {                                    /* reap every child that ended */
            int st;
            pid_t p;
            while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
                if (p != g_pid) continue;
                if (!g_down_ms) g_down_ms = now;                 /* a hang counts from the kill */
                if (WIFSIGNALED(st)) printf("watchdog: pid %d killed by signal %d, restarting\n", (int)p, WTERMSIG(st));
                else printf("watchdog: pid %d exited (%d), restarting\n", (int)p, WEXITSTATUS(st));
                g_pid = -1;
                spawn_server();
            }
        }
        if (g_pid == -1) { spawn_server(); continue; }            /* a failed spawn: try again */

        uint64_t beat = atomic_load(&g_h->beat);
        if (beat != g_last_beat) {
            g_last_beat = beat;
            g_beat_changed_ms = now;
            if (g_down_ms) {
                printf("watchdog: pid %d healthy, %llu ms after the old one went down\n", (int)g_pid,
                       (unsigned long long)(now - g_down_ms));
                g_down_ms = 0;
            }
        } else if (now - g_beat_changed_ms > STALL_MS && !g_down_ms) {
            printf("watchdog: no heartbeat for %llu ms: pid %d is hung, killing it\n",
                   (unsigned long long)(now - g_beat_changed_ms), (int)g_pid);
            g_down_ms = now;
            kill(g_pid, SIGKILL);                                 /* SIGCHLD then restarts it */
        }
    }
}
