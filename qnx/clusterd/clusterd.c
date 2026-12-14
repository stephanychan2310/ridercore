/* clusterd.c - RiderCore dashboard server (QNX 8.0), SCHED_RR 9, below the shell.
 * Serves web/ on RC_DASH_PORT and pushes live state 10x/s over Server-Sent Events.
 * One poll() loop over non-blocking sockets, so an open stream never blocks a button.
 * Data: crashd GET_STATE (send-up, timed), sensord's ring (read-only), /dev/rider
 * stats, heartbeat page. Chaos actions only in demo mode (-c).
 * Listens on 127.0.0.1 unless -b gives another address; from the host, use an SSH tunnel.
 *   clusterd [-c] [-b addr] [-w webdir] [-p port]      (run as root) */
#include <arpa/inet.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <strings.h>
#include <sys/dispatch.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "health.h"
#include "rcutil.h"
#include "webcheck.h"

#define MAX_CLIENTS 16
#define MAX_SSE     8
#define REQ_MAX     4096
#define IDLE_MS     5000u
#define PUSH_MS     100u
#define REPLY_MS    1000u                    /* a whole reply must go out within this */
#define FILE_MAX    (256 * 1024)

typedef struct {
    int      fd, sse;
    uint64_t since_ms;
    size_t   len;
    char     buf[REQ_MAX];
} client_t;

static client_t      g_cl[MAX_CLIENTS];
static int           g_demo, g_port = RC_DASH_PORT, g_coid = -1, g_have_st;
static const char   *g_web = RC_WEB_DIR;
static const char   *g_bind = "127.0.0.1";
static const ring_t *g_ring;
static rc_health_t  *g_health;
static rc_state_t    g_st;
static uint64_t      g_rx_ok, g_rx_lost, g_rx_rej, g_last_stats_ms;
static int32_t       g_last_pid[RC_P_COUNT];
static uint32_t      g_restarts[RC_P_COUNT];
static uint64_t      g_last_beat[RC_P_COUNT], g_beat_ms[RC_P_COUNT];
static char          g_json[4096];
static char          g_file[FILE_MAX];

static const char *PROC_NAMES[RC_P_COUNT] = {"sensord", "crashd", "recorder", "clusterd", "navmedia"};

/* ---- data ---------------------------------------------------------------- */
static void poll_crashd(void)
{
    rc_msg_simple_t m = {{.type = RC_MSG_GET_STATE}};
    if (g_coid == -1 && (g_coid = name_open(RC_CRASHD_NAME, 0)) == -1) { g_have_st = 0; return; }
    if (rc_send_timed(g_coid, &m, sizeof m, &g_st, sizeof g_st) == -1) {
        name_close(g_coid);
        g_coid = -1;
        g_have_st = 0;
        return;
    }
    g_have_st = 1;
}

static void poll_sensord_stats(void)          /* once a second, from /dev/rider */
{
    char buf[2048];
    int fd = open(RC_DEV_RIDER, O_RDONLY);
    if (fd == -1) return;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = '\0';
    const char *p = strstr(buf, "packets");
    unsigned long long ok, lost, rej;
    if (p && sscanf(p, "packets %llu ok, %llu lost, %llu rejected", &ok, &lost, &rej) == 3) {
        g_rx_ok = ok;
        g_rx_lost = lost;
        g_rx_rej = rej;
    }
}

static void poll_health(uint64_t now)
{
    for (int i = 0; i < RC_P_COUNT && g_health; i++) {
        int32_t pid = atomic_load(&g_health->pid[i]);
        uint64_t beat = atomic_load(&g_health->beat[i]);
        if (beat != g_last_beat[i]) { g_last_beat[i] = beat; g_beat_ms[i] = now; }
        if (pid != 0) {
            if (g_last_pid[i] != 0 && pid != g_last_pid[i]) g_restarts[i]++;
            g_last_pid[i] = pid;
        }
    }
}

static const char *state_str(int s)
{
    static const char *n[] = {"NORMAL", "IMPACT", "COUNTDOWN", "DISPATCHED", "CANCELLED"};
    return (unsigned)s <= RC_ST_CANCELLED ? n[s] : "UNKNOWN";
}

static const char *kind_str(int k)
{
    static const char *n[] = {"none", "fall", "upright collision", "borderline"};
    return (unsigned)k <= RC_KIND_BORDERLINE ? n[k] : "none";
}

static size_t g_jlen;

__attribute__((format(printf, 1, 2))) static void J(const char *fmt, ...)   /* append; stops when full */
{
    size_t room = sizeof g_json - g_jlen;
    if (room <= 1) return;
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(g_json + g_jlen, room, fmt, ap);
    va_end(ap);
    if (k > 0) g_jlen += (size_t)k < room ? (size_t)k : room - 1;
}

/* JSON-safe values: no NaN/Inf (would break JSON.parse for every viewer), and the crash
 * log's file name only if plain (the path comes from a SEAL_DONE message, so untrusted). */
static double fin(double x) { return rc_finite(x); }
static const char *safe_file(const rc_state_t *s) { return s->sealed ? rc_safe_filename(s->path, sizeof s->path) : ""; }

static size_t build_json(uint64_t now)
{
    g_jlen = 0;
    float speed = 0, lean = 0;
    if (g_ring) {
        uint64_t head = ring_head(g_ring);
        ring_entry_t e;
        if (head > 0 && ring_get(g_ring, head - 1, &e) == RING_OK) {
            speed = e.s.speed_mps * 3.6f;
            lean = e.s.lean_deg;
        }
    }
    const rc_state_t *s = &g_st;
    J("{\"crashd\":%s,\"demo\":%s,\"speed_kmh\":%.1f,\"lean\":%.1f,", g_have_st ? "true" : "false",
        g_demo ? "true" : "false", fin(speed), fin(lean));
    J("\"state\":\"%s\",\"kind\":\"%s\",\"countdown\":%d,\"severity\":%d,\"peak_g\":%.1f,\"crash_kmh\":%.0f,"
      "\"crash_lean\":%.0f,\"lat\":%.5f,\"lon\":%.5f,",
        g_have_st ? state_str(s->state) : "UNKNOWN", kind_str(s->kind), s->countdown_s, s->severity, fin(s->peak_g),
        fin(s->pre_speed_mps * 3.6), fin(s->max_lean_deg), s->lat_e7 / 1e7, s->lon_e7 / 1e7);
    J("\"sealed\":%s,\"records\":%u,\"file\":\"%s\",\"anchor\":\"", s->sealed ? "true" : "false", s->sealed_records,
        safe_file(s));
    for (int i = 0; i < 8 && s->sealed; i++) J("%02x", s->head[i]);
    J("\",\"sensor_lost\":%s,\"p50\":%u,\"p95\":%u,\"p99\":%u,\"max\":%u,", (!g_have_st || s->sensor_lost) ? "true" : "false",
        s->lat_p50_us, s->lat_p95_us, s->lat_p99_us, s->lat_max_us);
    J("\"rx_ok\":%" PRIu64 ",\"rx_lost\":%" PRIu64 ",\"rx_rej\":%" PRIu64 ",\"procs\":[", g_rx_ok, g_rx_lost, g_rx_rej);
    for (int i = 0; i < RC_P_COUNT; i++) {
        int32_t pid = g_health ? atomic_load(&g_health->pid[i]) : 0;
        int alive = pid > 0 && now - g_beat_ms[i] < RC_HEALTH_STALL_MS;
        if (i == RC_P_CLUSTERD) { pid = getpid(); alive = 1; }
        J("%s{\"name\":\"%s\",\"pid\":%d,\"alive\":%s,\"restarts\":%u}", i ? "," : "", PROC_NAMES[i], (int)pid,
            alive ? "true" : "false", g_restarts[i]);
    }
    J("]}");
    return g_jlen;
}

/* ---- HTTP ---------------------------------------------------------------- */
static void close_client(client_t *c)
{
    if (c->fd != -1) close(c->fd);
    c->fd = -1;
    c->sse = 0;
    c->len = 0;
}

/* Blocking send with ONE deadline for the whole reply: the timeout is recomputed before
 * every send(), so a client that reads a byte at a time can't hold the loop past it.
 * Returns 0 once everything is sent, -1 on error or deadline. */
static int send_all(int fd, const char *p, size_t n, uint64_t deadline_ms)
{
    int fl = fcntl(fd, F_GETFL), rc = 0;
    fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
    while (n > 0) {
        uint64_t now = rc_now_ms();
        if (now >= deadline_ms) { rc = -1; break; }
        uint64_t left = deadline_ms - now;                  /* >= 1 ms here: a zero timeval would mean "forever" */
        struct timeval tv = {(time_t)(left / 1000u), (suseconds_t)((left % 1000u) * 1000u)};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        ssize_t w = send(fd, p, n, 0);
        if (w <= 0) { rc = -1; break; }
        p += w;
        n -= (size_t)w;
    }
    fcntl(fd, F_SETFL, fl);
    return rc;
}

static void respond(client_t *c, int code, const char *reason, const char *ctype, const char *body, size_t len)
{
    char hdr[512];
    int h = snprintf(hdr, sizeof hdr,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\nContent-Security-Policy: frame-ancestors 'none'\r\n"
        "X-Frame-Options: DENY\r\nConnection: close\r\n\r\n", code, reason, ctype, len);
    if (h < 0 || (size_t)h >= sizeof hdr) { close_client(c); return; }   /* a cut header is a corrupt reply */
    uint64_t deadline = rc_now_ms() + REPLY_MS;
    if (send_all(c->fd, hdr, (size_t)h, deadline) == 0 && len) send_all(c->fd, body, len, deadline);
    close_client(c);
}

static void respond_json(client_t *c, int code, const char *reason, const char *json)
{
    respond(c, code, reason, "application/json", json, strlen(json));
}

static void serve_file(client_t *c, const char *name, const char *ctype)   /* name is a fixed literal */
{
    char path[512];
    int pl = snprintf(path, sizeof path, "%s/%s", g_web, name);
    if (pl < 0 || (size_t)pl >= sizeof path) { respond_json(c, 500, "Server Error", "{\"error\":\"web path too long\"}"); return; }
    FILE *f = fopen(path, "rb");
    if (!f) { respond_json(c, 404, "Not Found", "{\"error\":\"file missing on target\"}"); return; }
    size_t n = fread(g_file, 1, sizeof g_file, f);
    int too_big = n == sizeof g_file && fgetc(f) != EOF;      /* never serve half a file */
    int read_err = ferror(f);                                  /* ...or a short read */
    fclose(f);
    if (read_err) { respond_json(c, 500, "Server Error", "{\"error\":\"file read error\"}"); return; }
    if (too_big) { respond_json(c, 500, "Server Error", "{\"error\":\"file too large\"}"); return; }
    respond(c, 200, "OK", ctype, g_file, n);
}

static int sse_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CLIENTS; i++) n += g_cl[i].fd != -1 && g_cl[i].sse;
    return n;
}

static void push_one(client_t *c, size_t jlen)
{
    char msg[sizeof g_json + 16];
    int n = snprintf(msg, sizeof msg, "data: %.*s\n\n", (int)jlen, g_json);
    if (send(c->fd, msg, (size_t)n, 0) != n) close_client(c);   /* slow or gone: browser reconnects */
}

/* A PID from the heartbeat page, but only while that process is still beating. This
 * mitigates stale-PID kills: a PID left by a process that died may have been reused. */
static int32_t live_pid(int proc)
{
    if (!g_health) return 0;
    int32_t pid = atomic_load(&g_health->pid[proc]);
    if (pid <= 0 || pid != g_last_pid[proc] || rc_now_ms() - g_beat_ms[proc] >= RC_HEALTH_STALL_MS) return 0;
    return pid;
}

static void chaos(client_t *c, const char *action)
{
    if (!g_demo) { respond_json(c, 403, "Forbidden", "{\"error\":\"chaos actions need demo mode (-c)\"}"); return; }
    int32_t nav = live_pid(RC_P_NAVMEDIA);
    int32_t crd = live_pid(RC_P_CRASHD);
    if (!strcmp(action, "kill-nav") && nav > 0) {
        kill(nav, SIGKILL);
        respond_json(c, 200, "OK", "{\"ok\":true,\"msg\":\"navigation/music killed\"}");
    } else if (!strcmp(action, "hog") && nav > 0) {
        kill(nav, SIGUSR1);
        respond_json(c, 200, "OK", "{\"ok\":true,\"msg\":\"CPU hog on every core for 10 s\"}");
    } else if (!strcmp(action, "kill-crashd") && crd > 0) {
        kill(crd, SIGKILL);
        respond_json(c, 200, "OK", "{\"ok\":true,\"msg\":\"crashd killed\"}");
    } else if (!strcmp(action, "flood")) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)RIDER_UDP_PORT);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        for (int i = 0; fd != -1 && i < 3000; i++) sendto(fd, "garbage", 7, 0, (struct sockaddr *)&a, sizeof a);
        if (fd != -1) close(fd);
        respond_json(c, 200, "OK", "{\"ok\":true,\"msg\":\"3000 junk packets sent to the sensor port\"}");
    } else {
        respond_json(c, 404, "Not Found", "{\"error\":\"unknown action or target not running\"}");
    }
}

static void handle_request(client_t *c, uint64_t now)
{
    char method[8], path[128];
    if (sscanf(c->buf, "%7s %127s", method, path) != 2) { respond_json(c, 400, "Bad Request", "{\"error\":\"bad request\"}"); return; }
    /* Host must be localhost or an IP literal: a DNS-rebinding page arrives under its own name. */
    if (!rc_host_ok(c->buf)) { respond_json(c, 403, "Forbidden", "{\"error\":\"bad Host header\"}"); return; }
    char *q = strchr(path, '?');
    if (q) *q = '\0';
    int get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    /* POSTs need "X-RiderCore:". Other sites can't add a custom header without a CORS
     * preflight we never approve, so other tabs can't cancel calls or run chaos. */
    if (post && !rc_has_header(c->buf, "X-RiderCore:")) { respond_json(c, 403, "Forbidden", "{\"error\":\"missing X-RiderCore header\"}"); return; }

    if (get && !strcmp(path, "/"))          serve_file(c, "index.html", "text/html; charset=utf-8");
    else if (get && !strcmp(path, "/app.js"))    serve_file(c, "app.js", "text/javascript; charset=utf-8");
    else if (get && !strcmp(path, "/style.css")) serve_file(c, "style.css", "text/css; charset=utf-8");
    else if (get && !strcmp(path, "/events")) {
        if (sse_count() >= MAX_SSE) {                    /* full: drop the oldest stream, not the newcomer, */
            client_t *old = NULL;                        /* so parked connections can't lock a viewer out */
            for (int i = 0; i < MAX_CLIENTS; i++)
                if (g_cl[i].fd != -1 && g_cl[i].sse && (!old || g_cl[i].since_ms < old->since_ms)) old = &g_cl[i];
            if (old) close_client(old);
        }
        static const char hdr[] = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\n"
            "X-Content-Type-Options: nosniff\r\nContent-Security-Policy: frame-ancestors 'none'\r\n"
            "Connection: keep-alive\r\n\r\n";
        if (send_all(c->fd, hdr, sizeof hdr - 1, rc_now_ms() + REPLY_MS) != 0) { close_client(c); return; }
        c->sse = 1;
        c->since_ms = now;
        push_one(c, build_json(now));
    } else if (post && !strcmp(path, "/api/cancel")) {
        rc_msg_simple_t m = {{.type = RC_MSG_CANCEL}};
        rc_reply_t r = {0};
        int sent = -1;
        for (int attempt = 0; attempt < 2 && sent == -1; attempt++) {   /* crashd may have restarted: reconnect once */
            if (g_coid == -1) g_coid = name_open(RC_CRASHD_NAME, 0);
            if (g_coid == -1) break;
            sent = rc_send_timed(g_coid, &m, sizeof m, &r, sizeof r);
            if (sent == -1) { name_close(g_coid); g_coid = -1; }
        }
        if (sent == -1)
            respond_json(c, 503, "Unavailable", "{\"ok\":false,\"msg\":\"crashd not reachable\"}");
        else if (r.status == EOK)
            respond_json(c, 200, "OK", "{\"ok\":true,\"msg\":\"I'M OK sent: emergency call cancelled\"}");
        else
            respond_json(c, 200, "OK", "{\"ok\":false,\"msg\":\"nothing to cancel\"}");
    } else if (post && !strncmp(path, "/api/chaos/", 11)) {
        chaos(c, path + 11);
    } else if (get || post) {
        respond_json(c, 404, "Not Found", "{\"error\":\"not found\"}");
    } else {
        respond_json(c, 405, "Method Not Allowed", "{\"error\":\"method not allowed\"}");
    }
}

static void on_readable(client_t *c, uint64_t now)
{
    if (c->sse) {                                    /* a stream client sends nothing we use: drain it, EOF = gone */
        char tmp[64];
        if (recv(c->fd, tmp, sizeof tmp, 0) <= 0) close_client(c);
        return;
    }
    ssize_t n = recv(c->fd, c->buf + c->len, sizeof c->buf - 1 - c->len, 0);
    if (n <= 0) { close_client(c); return; }
    if (memchr(c->buf + c->len, '\0', (size_t)n)) {    /* would hide the end of the request from strstr */
        respond_json(c, 400, "Bad Request", "{\"error\":\"bad request\"}");
        return;
    }
    c->len += (size_t)n;
    c->buf[c->len] = '\0';
    if (strstr(c->buf, "\r\n\r\n")) handle_request(c, now);
    else if (c->len >= sizeof c->buf - 1) respond_json(c, 413, "Too Large", "{\"error\":\"request too large\"}");
}

/* ---- main ---------------------------------------------------------------- */
int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "cb:w:p:")) != -1) {
        switch (opt) {
        case 'c': g_demo = 1; break;
        case 'b': g_bind = optarg; break;
        case 'w': g_web = optarg; break;
        case 'p': g_port = rc_parse_int("clusterd", optarg, 1, 65535, "port"); break;
        default:  fprintf(stderr, "usage: clusterd [-c] [-b addr] [-w webdir] [-p port]\n"); return 2;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int i = 0; i < MAX_CLIENTS; i++) g_cl[i].fd = -1;
    g_health = rc_health_open();
    int prio_ok = rc_set_sched(SCHED_RR, RC_PRIO_CLUSTERD);

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    struct sockaddr_in a;
    if (ls == -1) rc_die("clusterd", "socket");
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)g_port);
    if (inet_pton(AF_INET, g_bind, &a.sin_addr) != 1) {
        fprintf(stderr, "clusterd: -b needs an IPv4 address, e.g. 127.0.0.1\n");
        return 2;
    }
    if (bind(ls, (struct sockaddr *)&a, sizeof a) == -1) rc_die("clusterd", "bind");
    if (listen(ls, 16) == -1) rc_die("clusterd", "listen");
    fcntl(ls, F_SETFL, fcntl(ls, F_GETFL) | O_NONBLOCK);
    printf("clusterd: dashboard on %s:%d | web files %s | chaos %s | %s %d\n", g_bind, g_port, g_web,
        g_demo ? "ON (demo mode)" : "off", prio_ok ? "SCHED_RR" : "default priority", RC_PRIO_CLUSTERD);

    uint64_t next_push = rc_now_ms();
    for (;;) {
        struct pollfd pfd[MAX_CLIENTS + 1];
        int map[MAX_CLIENTS + 1], n = 0;
        pfd[n].fd = ls;
        pfd[n].events = POLLIN;
        map[n++] = -1;
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (g_cl[i].fd != -1) {
                pfd[n].fd = g_cl[i].fd;
                pfd[n].events = POLLIN;
                map[n++] = i;
            }
        uint64_t now = rc_now_ms();
        int wait = next_push > now ? (int)(next_push - now) : 0;
        int pr = poll(pfd, (nfds_t)n, wait);
        if (pr == -1) {
            if (errno == EINTR) continue;                /* revents weren't filled in: don't read them */
            rc_die("clusterd", "poll");
        }
        now = rc_now_ms();

        for (int k = 0; pr > 0 && k < n; k++) {        /* pr == 0: timeout, nothing to read */
            if (!(pfd[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            if (map[k] == -1) {
                int fd;
                while ((fd = accept(ls, NULL, NULL)) != -1) {
                    int slot = -1;
                    for (int i = 0; i < MAX_CLIENTS && slot == -1; i++) if (g_cl[i].fd == -1) slot = i;
                    if (slot == -1) { close(fd); continue; }
                    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
                    g_cl[slot] = (client_t){.fd = fd, .since_ms = now};
                }
            } else if (g_cl[map[k]].fd != -1) {
                on_readable(&g_cl[map[k]], now);
            }
        }

        if (now >= next_push) {
            next_push = now + PUSH_MS;
            rc_health_beat(g_health, RC_P_CLUSTERD);
            if (!g_ring) g_ring = rc_ring_open_ro();
            poll_crashd();
            poll_health(now);
            if (now - g_last_stats_ms >= 1000u) {
                g_last_stats_ms = now;
                poll_sensord_stats();
            }
            size_t jlen = build_json(now);
            for (int i = 0; i < MAX_CLIENTS; i++) {
                client_t *c = &g_cl[i];
                if (c->fd == -1) continue;
                if (c->sse) push_one(c, jlen);
                else if (now - c->since_ms > IDLE_MS) close_client(c);
            }
        }
    }
}
