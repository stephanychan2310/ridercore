/* recorder.c - RiderCore black-box recorder (QNX 8.0), SCHED_FIFO 40.
 * On each STATE_CHANGED pulse (or every 100 ms) it asks crashd for the state. For an
 * accepted, unsealed crash it waits for 5 s of post-crash data (max RC_SEAL_WAIT_MS),
 * seals [crash_seq - 10 s, crash_seq + 5 s) from the ring into an HMAC-chained .rcl
 * file (temp file with O_EXCL, fsync, rename) and sends the head up to crashd.
 * Key: RIDER_HMAC_KEY (hex) or a key file from tools/keygen.py; only its fingerprint is shown.
 *   recorder [-k keyfile] [-d outdir] [-P priority]      (run as root) */
#include <inttypes.h>
#include <sys/dispatch.h>

#include "hashchain.h"
#include "health.h"
#include "hmac.h"
#include "rcutil.h"

#define WINDOW_MAX (RC_SEAL_PRE_SAMPLES + RC_SEAL_POST_SAMPLES)
#define KEY_MIN    16u
#define KEY_MAX    64u

static const char   *g_key_path = "/data/ridercore/device.key";
static const char   *g_out_dir  = "/data/ridercore";
static int           g_prio     = RC_PRIO_RECORDER;
static uint8_t       g_key[KEY_MAX];
static size_t        g_keylen;
static const ring_t *g_ring;
static rc_health_t  *g_health;
static int           g_chid = -1, g_self = -1, g_coid = -1;

static struct { int active; uint64_t crash_seq, deadline_ms; } g_job;
static int                g_have_pending;     /* sealed, crashd not told yet */
static rc_msg_seal_done_t g_pending;
static uint64_t           g_done_seq = UINT64_MAX;

static rider_sample_t g_samples[WINDOW_MAX];
static uint8_t        g_file[sizeof(rcl_header_t) + WINDOW_MAX * sizeof(rcl_record_t)];

static size_t parse_hex(const char *s, uint8_t *out, size_t cap)   /* 0 on error */
{
    size_t n = 0;
    int hi = -1;
    for (; *s; s++) {
        int c = (unsigned char)*s, v;
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else return 0;
        if (hi < 0) {
            hi = v;
        } else {
            if (n >= cap) return 0;
            out[n++] = (uint8_t)((hi << 4) | v);
            hi = -1;
        }
    }
    return hi < 0 ? n : 0;
}

static void load_key(void)
{
    char text[2 * KEY_MAX + 64];
    const char *src = "RIDER_HMAC_KEY", *env = getenv("RIDER_HMAC_KEY");
    if (env) {
        snprintf(text, sizeof text, "%s", env);
    } else {
        FILE *f = fopen(g_key_path, "r");
        if (!f) {
            fprintf(stderr, "recorder: no key at %s (%s). Make one with tools/keygen.py, copy it here, chmod 600.\n", g_key_path, strerror(errno));
            exit(1);
        }
        size_t n = fread(text, 1, sizeof text - 1, f);
        fclose(f);
        text[n] = '\0';
        src = g_key_path;
        struct stat st;
        if (stat(g_key_path, &st) == 0 && (st.st_mode & 077))
            fprintf(stderr, "recorder: WARNING %s is readable by other users - chmod 600 it\n", g_key_path);
    }
    g_keylen = parse_hex(text, g_key, sizeof g_key);
    rc_secure_zero(text, sizeof text);
    if (g_keylen < KEY_MIN) {
        fprintf(stderr, "recorder: key in %s must be %u..%u bytes of hex\n", src, KEY_MIN, KEY_MAX);
        exit(1);
    }
    uint8_t fp[SHA256_DIGEST_LEN];
    sha256(g_key, g_keylen, fp);
    printf("recorder: device key from %s (%zu bytes, fingerprint %02x%02x%02x%02x%02x%02x%02x%02x)\n", src,
        g_keylen, fp[0], fp[1], fp[2], fp[3], fp[4], fp[5], fp[6], fp[7]);
}

static void disconnect(void)
{
    if (g_coid != -1) name_close(g_coid);
    g_coid = -1;
}

static int subscribe(void)
{
    int coid = name_open(RC_CRASHD_NAME, 0);
    if (coid == -1) return -1;
    rc_msg_subscribe_t sm;
    memset(&sm, 0, sizeof sm);
    sm.hdr.type = RC_MSG_SUBSCRIBE;
    sm.hdr.role = RC_ROLE_RECORDER;
    SIGEV_PULSE_INIT(&sm.ev, g_self, g_prio, RC_PULSE_STATE_CHANGED, 0);
    rc_reply_t r = {0};
    if (rc_send_timed(coid, &sm, sizeof sm, &r, sizeof r) == -1 || r.status != EOK) {
        name_close(coid);
        return -1;
    }
    g_coid = coid;
    printf("recorder: subscribed to crashd\n");
    return 0;
}

static int get_state(rc_state_t *st)
{
    rc_msg_simple_t m = {{.type = RC_MSG_GET_STATE}};
    if (g_coid == -1) return -1;
    if (rc_send_timed(g_coid, &m, sizeof m, st, sizeof *st) == -1) {
        printf("recorder: lost crashd, will reconnect\n");
        disconnect();
        return -1;
    }
    return 0;
}

static int write_atomic(const char *path, const uint8_t *buf, size_t len)
{
    char tmp[sizeof g_pending.path + 8];
    int tl = snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (tl < 0 || (size_t)tl >= sizeof tmp) { errno = ENAMETOOLONG; return -1; }
    unlink(tmp);                                       /* removes a leftover or planted link itself */
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd == -1) return -1;
    for (size_t off = 0; off < len;) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0) { close(fd); unlink(tmp); return -1; }
        off += (size_t)w;
    }
    int rc1 = fsync(fd), rc2 = close(fd);
    if (rc1 == -1 || rc2 == -1 || rename(tmp, path) == -1) { unlink(tmp); return -1; }
    return 0;
}

static void seal_now(uint64_t crash_seq)
{
    uint64_t head = ring_head(g_ring);
    uint64_t first = crash_seq >= RC_SEAL_PRE_SAMPLES ? crash_seq - RC_SEAL_PRE_SAMPLES : 0;
    uint64_t end = crash_seq + RC_SEAL_POST_SAMPLES;
    if (end > head) end = head;
    uint32_t n = 0, missing = 0;
    for (uint64_t q = first; q < end && n < WINDOW_MAX; q++) {
        ring_entry_t e;
        if (ring_get(g_ring, q, &e) == RING_OK) g_samples[n++] = e.s;
        else missing++;
    }

    g_job.active = 0;
    g_done_seq = crash_seq;                            /* errors below are not retried */
    struct timespec rt;
    clock_gettime(CLOCK_REALTIME, &rt);
    uint8_t head_hash[SHA256_DIGEST_LEN];
    rcl_status_t rs = rcl_seal(g_key, g_keylen, g_samples, n, crash_seq,
        (uint64_t)rt.tv_sec * 1000000u + (uint64_t)rt.tv_nsec / 1000u, g_file, sizeof g_file, head_hash);
    if (rs != RCL_OK) {
        printf("recorder: ERROR sealing crash_seq %" PRIu64 ": %s\n", crash_seq, rcl_status_str(rs));
        return;
    }
    char path[sizeof g_pending.path];
    int pl = snprintf(path, sizeof path, "%s/crash_%lld_%" PRIu64 ".rcl", g_out_dir, (long long)rt.tv_sec, crash_seq);
    if (pl < 0 || (size_t)pl >= sizeof path || write_atomic(path, g_file, rcl_file_size(n)) == -1) {
        printf("recorder: ERROR writing black box to %s: %s\n", g_out_dir, strerror(errno));
        return;
    }

    memset(&g_pending, 0, sizeof g_pending);
    g_pending.hdr.type = RC_MSG_SEAL_DONE;
    g_pending.crash_seq = crash_seq;
    g_pending.records = n;
    memcpy(g_pending.head, head_hash, sizeof g_pending.head);
    memcpy(g_pending.path, path, sizeof g_pending.path);
    g_have_pending = 1;
    g_done_seq = UINT64_MAX;                           /* done only once crashd has it */
    printf("recorder: SEALED crash_seq %" PRIu64 ": %u records (%u missing) -> %s  anchor %02x%02x%02x%02x...\n",
           crash_seq, n, missing, path, head_hash[0], head_hash[1], head_hash[2], head_hash[3]);
}

static void send_pending(void)
{
    rc_reply_t r = {0};
    if (!g_have_pending || g_coid == -1) return;
    if (rc_send_timed(g_coid, &g_pending, sizeof g_pending, &r, sizeof r) == -1) {
        disconnect();
        return;
    }
    if (r.status == EOK) printf("recorder: crashd has the anchor (seal acknowledged)\n");
    else printf("recorder: crashd says that crash is no longer active (%s); file kept\n", strerror(r.status));
    g_done_seq = g_pending.crash_seq;
    g_have_pending = 0;
}

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "k:d:P:")) != -1) {
        switch (opt) {
        case 'k': g_key_path = optarg; break;
        case 'd': g_out_dir = optarg; break;
        case 'P': g_prio = rc_parse_int("recorder", optarg, 1, RC_PRIO_SUPERVISOR - 1, "priority"); break;
        default:
            fprintf(stderr, "usage: recorder [-k keyfile] [-d outdir] [-P priority 1-%d]\n", RC_PRIO_SUPERVISOR - 1);
            return 2;
        }
    }
    {   /* fail now, not at crash time: the longest file name must fit the 64-byte path field */
        char probe[sizeof g_pending.path];
        int pl = snprintf(probe, sizeof probe, "%s/crash_%lld_%" PRIu64 ".rcl", g_out_dir, 9999999999LL, UINT64_MAX);
        if (pl < 0 || (size_t)pl >= sizeof probe) {
            fprintf(stderr, "recorder: output folder name too long (-d max %zu characters)\n",
                    sizeof probe - 1 - ((pl > 0 ? (size_t)pl : 0) - strlen(g_out_dir)));
            return 2;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    load_key();
    if (mkdir(g_out_dir, 0755) == -1 && errno != EEXIST) rc_die("recorder", "mkdir");
    g_health = rc_health_open();
    if ((g_chid = ChannelCreate(0)) == -1) rc_die("recorder", "ChannelCreate");
    if ((g_self = ConnectAttach(0, 0, g_chid, _NTO_SIDE_CHANNEL, 0)) == -1) rc_die("recorder", "ConnectAttach");
    int prio_ok = rc_set_fifo(g_prio);
    printf("recorder: %s %d | output %s | window %u before + %u after impact\n",
        prio_ok ? "SCHED_FIFO" : "default priority (not root?)", g_prio, g_out_dir, RC_SEAL_PRE_SAMPLES, RC_SEAL_POST_SAMPLES);

    for (int said_waiting = 0;;) {
        rc_health_beat(g_health, RC_P_RECORDER);
        if (!g_ring && (g_ring = rc_ring_open_ro()))
            printf("recorder: attached to %s%s (read-only)\n", RC_SHM_SHOWN_AS, RC_SHM_RING);
        if (g_coid == -1 && subscribe() == -1 && !said_waiting) {
            printf("recorder: waiting for crashd...\n");
            said_waiting = 1;
        }
        if (g_coid != -1) said_waiting = 0;

        struct _pulse p;
        uint64_t to = (uint64_t)RC_HEALTH_BEAT_MS * 1000000ULL;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &to, NULL);
        (void)MsgReceivePulse(g_chid, &p, sizeof p, NULL);

        rc_state_t st;
        if (get_state(&st) == 0) {
            int accepted = st.state == RC_ST_COUNTDOWN || st.state == RC_ST_DISPATCHED || st.state == RC_ST_CANCELLED;
            if (accepted && !st.sealed && st.crash_seq != g_done_seq && !g_have_pending &&
                !(g_job.active && g_job.crash_seq == st.crash_seq)) {
                g_job.active = 1;
                g_job.crash_seq = st.crash_seq;
                g_job.deadline_ms = rc_now_ms() + RC_SEAL_WAIT_MS;
                printf("recorder: crash_seq %" PRIu64 " accepted - collecting 5 s of post-crash data\n", st.crash_seq);
            }
            if (g_have_pending && st.sealed && st.crash_seq == g_pending.crash_seq) {
                g_done_seq = g_pending.crash_seq;
                g_have_pending = 0;
            }
        }
        if (g_job.active && g_ring) {
            int complete = ring_head(g_ring) >= g_job.crash_seq + RC_SEAL_POST_SAMPLES;
            if (complete || rc_now_ms() >= g_job.deadline_ms) {
                if (!complete) printf("recorder: sensor stopped early - sealing the samples that exist\n");
                seal_now(g_job.crash_seq);
            }
        }
        send_pending();
    }
}
