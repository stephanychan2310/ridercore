/* supervisor.c - RiderCore process supervisor (QNX 8.0), SCHED_FIFO 55.
 * Starts sensord, crashd, recorder (required) and clusterd, navmedia (if installed), restarts
 * any that die (SIGCHLD wakes it at once) or hang (heartbeat stalls), backing off 250 ms -> 5 s
 * on crash loops. Children start at normal priority with an empty signal mask, so they don't
 * inherit 55 or our blocked signals. -c is forwarded to clusterd only (dashboard demo mode).
 *   supervisor [-c] [-d bindir]      (run as root, normally via run_all.sh) */
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <sys/wait.h>

#include "health.h"
#include "rcutil.h"

extern char **environ;

#define TICK_MS        100u
#define GRACE_MS       3000u
#define QUICK_DEATH_MS 10000u
#define BACKOFF_MAX_MS 5000u

typedef struct {
    const char *name;
    int         proc;
    uint32_t    start_delay_ms;
    int         required, takes_demo, present;
    pid_t       pid;
    uint64_t    started_ms, died_ms, next_start_ms, backoff_ms, last_beat, last_beat_change_ms;
    int         healthy_logged;
    uint32_t    restarts;
} child_t;

static child_t g_kids[] = {
    {.name = "sensord",  .proc = RC_P_SENSORD,  .start_delay_ms = 0,    .required = 1},
    {.name = "crashd",   .proc = RC_P_CRASHD,   .start_delay_ms = 300,  .required = 1},
    {.name = "recorder", .proc = RC_P_RECORDER, .start_delay_ms = 600,  .required = 1},
    {.name = "clusterd", .proc = RC_P_CLUSTERD, .start_delay_ms = 900,  .takes_demo = 1},
    {.name = "navmedia", .proc = RC_P_NAVMEDIA, .start_delay_ms = 1200},
};

#define NKIDS (sizeof g_kids / sizeof g_kids[0])

static const char  *g_dir = ".";
static int          g_demo;
static rc_health_t *g_health;

static void on_sigchld(int sig) { (void)sig; }   /* never runs; makes SIGCHLD queue for sigtimedwait */

static void forget_pid(pid_t pid)
{
    for (size_t i = 0; i < NKIDS; i++)
        if (g_kids[i].pid == pid) {
            g_kids[i].pid = 0;
            if (g_health) atomic_store(&g_health->pid[g_kids[i].proc], 0);
        }
}

static void spawn_kid(child_t *k, uint64_t now)
{
    char path[PATH_MAX];
    char *argv[] = {(char *)k->name, NULL, NULL};
    if (k->takes_demo && g_demo) argv[1] = "-c";      /* demo mode reaches clusterd only */
    snprintf(path, sizeof path, "%s/%s", g_dir, k->name);

    posix_spawnattr_t attr;
    sigset_t none;
    struct sched_param sp;
    posix_spawnattr_init(&attr);
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attr, &none);
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = RC_PRIO_SHELL;

    posix_spawnattr_setschedpolicy(&attr, SCHED_RR);
    posix_spawnattr_setschedparam(&attr, &sp);
    posix_spawnattr_setflags(&attr, (short)(POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM));

    pid_t pid;
    int rc = posix_spawn(&pid, path, NULL, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        rc_log("supervisor: cannot start %s: %s (retry in 2 s)", path, strerror(rc));
        k->next_start_ms = now + 2000u;
        return;
    }
    k->pid = pid;
    k->started_ms = k->last_beat_change_ms = now;
    k->healthy_logged = 0;
    if (g_health) {
        k->last_beat = atomic_load(&g_health->beat[k->proc]);
        atomic_store(&g_health->pid[k->proc], (int32_t)pid);
    }
    if (k->died_ms)
        rc_log("supervisor: restarted %s as pid %d, %" PRIu64 " ms after it went down (restart #%u)", k->name, (int)pid, now - k->died_ms, k->restarts);
    else
        rc_log("supervisor: started %s (pid %d)", k->name, (int)pid);
}

static void reap(uint64_t now)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (size_t i = 0; i < NKIDS; i++) {
            child_t *k = &g_kids[i];
            if (k->pid != pid) continue;
            char why[64];

            if (WIFSIGNALED(status)) snprintf(why, sizeof why, "killed by signal %d", WTERMSIG(status));
            else snprintf(why, sizeof why, "exited with code %d", WEXITSTATUS(status));
            uint64_t lived = now - k->started_ms;
            if (lived >= QUICK_DEATH_MS) k->backoff_ms = 0;
            else k->backoff_ms = k->backoff_ms == 0 ? 250u : (k->backoff_ms * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : k->backoff_ms * 2);
            k->died_ms = now;
            k->next_start_ms = now + k->backoff_ms;
            k->restarts++;
            forget_pid(pid);
            rc_log("supervisor: %s (pid %d) %s after %" PRIu64 " ms - restarting in %" PRIu64 " ms", k->name, (int)pid, why, lived, k->backoff_ms);
            break;
        }
    }
}

static void check_heartbeat(child_t *k, uint64_t now)
{
    if (k->pid <= 0 || !g_health) return;
    uint64_t b = atomic_load(&g_health->beat[k->proc]);

    if (b != k->last_beat) {
        k->last_beat = b;
        k->last_beat_change_ms = now;
        if (!k->healthy_logged && k->died_ms)
            rc_log("supervisor: %s healthy again - first heartbeat %" PRIu64 " ms after it went down", k->name, now - k->died_ms);
        k->healthy_logged = 1;
    } else if (now - k->started_ms > GRACE_MS && now - k->last_beat_change_ms > RC_HEALTH_STALL_MS) {
        rc_log("supervisor: %s HUNG - no heartbeat for %" PRIu64 " ms, killing pid %d", k->name, now - k->last_beat_change_ms, (int)k->pid);
        kill(k->pid, SIGKILL);
        k->last_beat_change_ms = now;
    }
}

static void shutdown_all(void)
{
    rc_log("supervisor: stopping everything");
    for (size_t i = 0; i < NKIDS; i++)
        if (g_kids[i].pid > 0) kill(g_kids[i].pid, SIGTERM);
    for (uint64_t until = rc_now_ms() + 1500u;; usleep(50000)) {
        pid_t p;
        int alive = 0;
        while ((p = waitpid(-1, NULL, WNOHANG)) > 0) forget_pid(p);
        for (size_t i = 0; i < NKIDS; i++) alive |= g_kids[i].pid > 0;
        if (!alive || rc_now_ms() >= until) break;
    }
    for (size_t i = 0; i < NKIDS; i++)
        if (g_kids[i].pid > 0) {
            pid_t p = g_kids[i].pid;
            kill(p, SIGKILL);
            waitpid(p, NULL, 0);
            forget_pid(p);
        }
    rc_log("supervisor: stopped");
    usleep(200000);
}

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "cd:")) != -1) {
        if (opt == 'c') g_demo = 1;
        else if (opt == 'd') g_dir = optarg;
        else { fprintf(stderr, "usage: supervisor [-c] [-d bindir]\n"); return 2; }
    }
    for (size_t i = 0; i < NKIDS; i++) {
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s/%s", g_dir, g_kids[i].name);
        g_kids[i].present = access(path, X_OK) == 0;
        if (!g_kids[i].present && g_kids[i].required) {
            fprintf(stderr, "supervisor: %s missing or not executable (chmod +x?)\n", path);
            return 1;
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigchld;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGCHLD, &sa, NULL);
    sigset_t set;                                   /* block before creating threads */
    sigemptyset(&set);
    sigaddset(&set, SIGCHLD);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    pthread_sigmask(SIG_BLOCK, &set, NULL);

    if (rc_log_start() == -1) { perror("supervisor: logger"); return 1; }
    g_health = rc_health_open();
    int prio_ok = rc_set_fifo(RC_PRIO_SUPERVISOR);
    rc_log("supervisor: %s %d | hang = no heartbeat for %u ms | binaries in %s | demo %s",
        prio_ok ? "SCHED_FIFO" : "default priority (not root?)", RC_PRIO_SUPERVISOR, RC_HEALTH_STALL_MS, g_dir,
        g_demo ? "on" : "off");

    uint64_t t0 = rc_now_ms();
    for (size_t i = 0; i < NKIDS; i++) {
        g_kids[i].next_start_ms = t0 + g_kids[i].start_delay_ms;
        if (!g_kids[i].present) rc_log("supervisor: %s not installed - skipped", g_kids[i].name);
    }

    for (;;) {
        struct timespec to = {0, (long)TICK_MS * 1000000L};
        siginfo_t si;
        int sig = sigtimedwait(&set, &si, &to);
        if (sig == SIGTERM || sig == SIGINT) break;
        uint64_t now = rc_now_ms();
        reap(now);
        for (size_t i = 0; i < NKIDS; i++) {
            if (!g_kids[i].present) continue;
            if (g_kids[i].pid == 0 && now >= g_kids[i].next_start_ms) spawn_kid(&g_kids[i], now);
            check_heartbeat(&g_kids[i], now);
        }
    }
    shutdown_all();
    return 0;
}
