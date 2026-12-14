/*
 * test_core.c - host unit + scenario tests for the pure-C RiderCore core.
 * build/test_core <data_dir> <out_dir>
 * data_dir: CSVs + manifest.txt from tools/scenario_gen.py batch
 * out_dir : receives sample.rcl + sample.head for the Python cross-check
 */
#define __USE_MINGW_ANSI_STDIO 1 /* C99 printf on MinGW */
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "detector.h"
#include "ecall.h"
#include "hashchain.h"
#include "hmac.h"
#include "rider_proto.h"
#include "ring.h"
#include "sha256.h"

/* Clearly labelled dummy key, shared with tools/verify.py --test-key. NOT a secret. */
static const uint8_t TEST_KEY[] = "RIDERCORE-TEST-KEY-NOT-SECRET-00";
#define TEST_KEY_LEN (sizeof TEST_KEY - 1)

static int g_pass, g_fail;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        if (cond) {                                                           \
            g_pass++;                                                         \
        } else {                                                              \
            g_fail++;                                                         \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);                     \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
        }                                                                     \
    } while (0)

static void to_hex(const uint8_t *b, size_t n, char *out)
{
    static const char *hx = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hx[b[i] >> 4];
        out[2 * i + 1] = hx[b[i] & 15u];
    }
    out[2 * n] = '\0';
}

static int hex_eq(const uint8_t *digest, const char *hex)
{
    char buf[2 * SHA256_DIGEST_LEN + 1];
    to_hex(digest, SHA256_DIGEST_LEN, buf);
    return strcmp(buf, hex) == 0;
}

static void test_proto(void)
{
    printf("[proto] wire layout\n");
    CHECK(sizeof(rider_sample_t) == 64, "size %zu", sizeof(rider_sample_t));
    CHECK(offsetof(rider_sample_t, magic) == 0, "magic");
    CHECK(offsetof(rider_sample_t, version) == 4, "version");
    CHECK(offsetof(rider_sample_t, flags) == 6, "flags");
    CHECK(offsetof(rider_sample_t, seq) == 8, "seq");
    CHECK(offsetof(rider_sample_t, reserved) == 12, "reserved");
    CHECK(offsetof(rider_sample_t, sim_ts_us) == 16, "sim_ts_us");
    CHECK(offsetof(rider_sample_t, ax) == 24, "ax");
    CHECK(offsetof(rider_sample_t, gx) == 36, "gx");
    CHECK(offsetof(rider_sample_t, speed_mps) == 48, "speed");
    CHECK(offsetof(rider_sample_t, lean_deg) == 52, "lean");
    CHECK(offsetof(rider_sample_t, lat_e7) == 56, "lat");
    CHECK(offsetof(rider_sample_t, lon_e7) == 60, "lon");
    uint8_t b[4];
    uint32_t m = RIDER_MAGIC;
    memcpy(b, &m, 4);
    CHECK(b[0] == 'R' && b[1] == 'I' && b[2] == 'D' && b[3] == 'E', "magic bytes spell RIDE");
}

static void test_sha256(void)
{
    printf("[sha256] NIST FIPS 180-4 vectors\n");
    uint8_t d[32];
    sha256("", 0, d);
    CHECK(hex_eq(d, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "empty");
    sha256("abc", 3, d);
    CHECK(hex_eq(d, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "abc");
    const char *m2 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha256(m2, strlen(m2), d);
    CHECK(hex_eq(d, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"), "448-bit");

    sha256_ctx_t c;
    uint8_t a[1000];
    memset(a, 'a', sizeof a);
    sha256_init(&c);
    for (int i = 0; i < 1000; i++) sha256_update(&c, a, sizeof a);   /* 1,000,000 x 'a' */
    sha256_final(&c, d);
    CHECK(hex_eq(d, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"), "million a");

    /* Incremental updates of odd sizes must equal one-shot. */
    uint8_t one[32], inc[32], msg[300];
    for (int i = 0; i < 300; i++) msg[i] = (uint8_t)(i * 7);
    sha256(msg, sizeof msg, one);
    sha256_init(&c);
    sha256_update(&c, msg, 1);
    sha256_update(&c, msg + 1, 63);
    sha256_update(&c, msg + 64, 100);
    sha256_update(&c, msg + 164, 136);
    sha256_final(&c, inc);
    CHECK(memcmp(one, inc, 32) == 0, "incremental == one-shot");
}

static void test_hmac(void)
{
    printf("[hmac] RFC 4231 vectors\n");
    uint8_t d[32];
    uint8_t k1[20];
    memset(k1, 0x0b, sizeof k1);
    hmac_sha256(k1, sizeof k1, "Hi There", 8, d);
    CHECK(hex_eq(d, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"), "TC1");

    hmac_sha256((const uint8_t *)"Jefe", 4, "what do ya want for nothing?", 28, d);
    CHECK(hex_eq(d, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"), "TC2");

    uint8_t k6[131];
    memset(k6, 0xaa, sizeof k6);
    const char *m6 = "Test Using Larger Than Block-Size Key - Hash Key First";
    hmac_sha256(k6, sizeof k6, m6, strlen(m6), d);
    CHECK(hex_eq(d, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"), "TC6 long key");
}

static ring_t g_ring;

static rider_sample_t mk_sample(uint64_t i)
{
    rider_sample_t s;
    memset(&s, 0, sizeof s);
    s.magic = RIDER_MAGIC;
    s.version = RIDER_PROTO_VER;
    s.seq = (uint32_t)i;
    s.sim_ts_us = i * 10000u;
    s.ax = (float)(i & 0xFFFFu);
    return s;
}

static void test_ring(void)
{
    printf("[ring] wraparound / overrun / empty\n");
    ring_init(&g_ring);
    ring_entry_t e;
    CHECK(ring_get(&g_ring, 0, &e) == RING_EMPTY, "empty ring");

    const uint64_t N = 3 * RING_SLOTS + 123;    /* wraps the ring several times */
    for (uint64_t i = 0; i < N; i++) {
        rider_sample_t s = mk_sample(i);
        CHECK(ring_push(&g_ring, &s, i * 3u) == i, "push returns seq");
    }
    CHECK(ring_head(&g_ring) == N, "head == N");
    CHECK(ring_get(&g_ring, N, &e) == RING_EMPTY, "future seq is EMPTY");
    CHECK(ring_get(&g_ring, N - RING_SLOTS, &e) == RING_OVERRUN, "oldest-possible slot treated as overrun");
    CHECK(ring_get(&g_ring, 0, &e) == RING_OVERRUN, "old seq is OVERRUN");

    int ok = 1;
    for (uint64_t q = N - RING_SLOTS + 1; q < N; q++) {
        if (ring_get(&g_ring, q, &e) != RING_OK || e.seq != q || e.s.seq != (uint32_t)q ||
            e.rx_cycles != q * 3u || e.s.ax != (float)(q & 0xFFFFu)) {
            ok = 0;
            break;
        }
    }
    CHECK(ok, "last RING_SLOTS-1 entries readable and intact");

    static ring_entry_t win[1500];
    CHECK(ring_copy(&g_ring, N - 1500, 1500, win) == RING_OK, "copy 1500-sample window");
    CHECK(win[0].seq == N - 1500 && win[1499].seq == N - 1, "window bounds");
    CHECK(ring_copy(&g_ring, N - RING_SLOTS - 100, 1500, win) == RING_OVERRUN, "window partly overwritten");
    CHECK(ring_copy(&g_ring, N - 100, 200, win) == RING_EMPTY, "window not yet written");

    /* Writer crashed mid-push of seq `next` (lock stuck odd, bytes torn), then restarted. */
    uint64_t next = ring_head(&g_ring);
    ring_slot_t *sl = &g_ring.slot[next & RING_MASK];
    atomic_store(&sl->lock, atomic_load(&sl->lock) + 1);   /* odd: "writing" */
    memset(&sl->e, 0xAB, sizeof sl->e);                    /* torn garbage   */
    CHECK(ring_get(&g_ring, next - RING_SLOTS, &e) == RING_OVERRUN, "torn slot unreachable via ring_get");
    ring_recover(&g_ring);
    CHECK((atomic_load(&sl->lock) & 1u) == 0, "recover leaves the lock even");
    CHECK(ring_head(&g_ring) == N, "recover keeps write_seq (no data loss)");
    CHECK(ring_get(&g_ring, N - 1, &e) == RING_OK && e.seq == N - 1, "old data still readable after recover");
    rider_sample_t s2 = mk_sample(next);
    ring_push(&g_ring, &s2, 7u);
    CHECK(ring_get(&g_ring, next, &e) == RING_OK && e.rx_cycles == 7u && e.s.seq == (uint32_t)next, "new writer overwrites the torn slot cleanly");
}

/* Producer thread hammers the ring while the consumer reads: no torn reads allowed. */
#define STRESS_N 2000000u
static atomic_int g_done;

static void *producer(void *arg)
{
    (void)arg;
    for (uint64_t i = 0; i < STRESS_N; i++) {
        rider_sample_t s = mk_sample(i);
        ring_push(&g_ring, &s, i * 3u);
    }
    atomic_store(&g_done, 1);
    return NULL;
}

static void test_ring_concurrent(void)
{
    printf("[ring] concurrent producer/consumer (%u samples)\n", STRESS_N);
    ring_init(&g_ring);
    atomic_store(&g_done, 0);
    pthread_t th;
    CHECK(pthread_create(&th, NULL, producer, NULL) == 0, "thread start");

    uint64_t next = 0, read_ok = 0, overruns = 0, torn = 0;
    ring_entry_t e;
    for (;;) {
        ring_status_t st = ring_get(&g_ring, next, &e);
        if (st == RING_OK) {
            if (e.seq != next || e.s.seq != (uint32_t)next || e.rx_cycles != next * 3u ||
                e.s.ax != (float)(next & 0xFFFFu) || e.s.sim_ts_us != next * 10000u)
                torn++;
            read_ok++;
            next++;
        } else if (st == RING_OVERRUN) {
            overruns++;
            uint64_t h = ring_head(&g_ring);
            next = h > RING_SLOTS / 2 ? h - RING_SLOTS / 2 : 0;   /* skip ahead like crashd would */
        } else if (atomic_load(&g_done) && next >= ring_head(&g_ring)) {
            break;
        } else {
            sched_yield();
        }
    }
    pthread_join(th, NULL);
    printf("  read %" PRIu64 " ok, %" PRIu64 " overrun skips, %" PRIu64 " torn\n", read_ok, overruns, torn);
    CHECK(torn == 0, "no torn reads");
    CHECK(read_ok > 0, "consumer made progress");
}

static void test_hashchain(void)
{
    printf("[hashchain] seal / verify / tamper / forge\n");
    enum { N = 300 };
    static rider_sample_t s[N];
    for (uint32_t i = 0; i < N; i++) s[i] = mk_sample(i);

    size_t sz = rcl_file_size(N);
    uint8_t *buf = malloc(sz), *cp = malloc(sz);
    uint8_t head[32];
    rcl_result_t r;
    CHECK(buf && cp, "alloc");
    if (!buf || !cp) return;

    CHECK(rcl_seal(TEST_KEY, TEST_KEY_LEN, s, N, 123, 456, buf, sz - 1, head) == RCL_ERR_SPACE, "small buffer");
    CHECK(rcl_seal(TEST_KEY, TEST_KEY_LEN, s, N, 123, 456, buf, sz, head) == RCL_OK, "seal");
    CHECK(rcl_verify(TEST_KEY, TEST_KEY_LEN, buf, sz, head, &r) == RCL_OK, "verify with anchor");
    CHECK(r.count == N && r.impact_seq == 123, "header fields");

    /* naive attacker: one byte in record 150's speed field */
    memcpy(cp, buf, sz);
    cp[sizeof(rcl_header_t) + 150 * sizeof(rcl_record_t) + offsetof(rider_sample_t, speed_mps)] ^= 0x01;
    CHECK(rcl_verify(TEST_KEY, TEST_KEY_LEN, cp, sz, NULL, &r) == RCL_BAD_RECORD && r.bad_index == 150,
          "one-byte edit caught at record 150 (got %s idx %u)", rcl_status_str(r.status), r.bad_index);

    /* header edit (impact_seq) */
    memcpy(cp, buf, sz);
    cp[offsetof(rcl_header_t, impact_seq)] ^= 0x01;
    CHECK(rcl_verify(TEST_KEY, TEST_KEY_LEN, cp, sz, NULL, &r) == RCL_BAD_GENESIS, "header edit caught");

    /* truncation */
    CHECK(rcl_verify(TEST_KEY, TEST_KEY_LEN, buf, sz - sizeof(rcl_record_t), NULL, &r) == RCL_BAD_LENGTH,
          "truncation caught");

    /* wrong key (attacker recomputed the chain with their own key) */
    static const uint8_t evil[] = "attacker-guess";
    uint8_t evil_head[32];
    s[150].speed_mps = 3.0f;
    CHECK(rcl_seal(evil, sizeof evil - 1, s, N, 123, 456, cp, sz, evil_head) == RCL_OK, "forge with wrong key");
    CHECK(rcl_verify(TEST_KEY, TEST_KEY_LEN, cp, sz, NULL, &r) == RCL_BAD_GENESIS, "wrong-key forgery caught");

    /* stolen key: chain is self-consistent, but dispatch already holds the real head */
    uint8_t forged_head[32];
    CHECK(rcl_seal(TEST_KEY, TEST_KEY_LEN, s, N, 123, 456, cp, sz, forged_head) == RCL_OK, "forge with real key");
    CHECK(rcl_verify(TEST_KEY, TEST_KEY_LEN, cp, sz, NULL, &r) == RCL_OK, "forgery passes without anchor");
    CHECK(rcl_verify(TEST_KEY, TEST_KEY_LEN, cp, sz, head, &r) == RCL_ANCHOR_MISMATCH, "anchor catches forgery");

    free(buf);
    free(cp);
}

#define MAX_ROWS 4096
static rider_sample_t g_rows[MAX_ROWS];

static int load_csv(const char *path, rider_sample_t *rows, int max)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[512];
    int n = 0;
    if (!fgets(line, sizeof line, f)) {   /* header */
        fclose(f);
        return 0;
    }
    while (n < max && fgets(line, sizeof line, f)) {
        char *p = line, *e;
        double v[13];
        int k;
        for (k = 0; k < 13; k++) {
            v[k] = strtod(p, &e);
            if (e == p) break;
            p = (*e == ',') ? e + 1 : e;
        }
        if (k < 13) continue;
        rider_sample_t *s = &rows[n++];
        memset(s, 0, sizeof *s);
        s->magic = RIDER_MAGIC;
        s->version = RIDER_PROTO_VER;
        s->seq = (uint32_t)v[0];
        s->sim_ts_us = (uint64_t)v[1];
        s->flags = (uint16_t)v[2];
        s->ax = (float)v[3];  s->ay = (float)v[4];  s->az = (float)v[5];
        s->gx = (float)v[6];  s->gy = (float)v[7];  s->gz = (float)v[8];
        s->speed_mps = (float)v[9];
        s->lean_deg = (float)v[10];
        s->lat_e7 = (int32_t)v[11];
        s->lon_e7 = (int32_t)v[12];
    }
    fclose(f);
    return n;
}

typedef struct {
    int confirmed, borderline, impacts, drops;
    uint64_t signature;      /* hash of (event, seq) sequence */
    uint64_t confirm_delay_us;
    det_kind_t kind;
} run_result_t;

static run_result_t run_detector(const rider_sample_t *rows, int n, int scramble_flags)
{
    detector_t d;
    det_init(&d, NULL);
    run_result_t res;
    memset(&res, 0, sizeof res);
    res.signature = UINT64_C(1469598103934665603);
    uint32_t lcg = 12345u;
    for (int i = 0; i < n; i++) {
        rider_sample_t s = rows[i];
        if (scramble_flags) {
            lcg = lcg * 1103515245u + 12345u;
            s.flags = (uint16_t)(lcg >> 16);
        }
        det_event_t ev = det_step(&d, &s, (uint64_t)i);
        if (ev != DET_EV_NONE) res.signature = (res.signature ^ ((uint64_t)ev << 32 | (uint64_t)i)) * UINT64_C(1099511628211);
        if (ev == DET_EV_IMPACT) res.impacts++;
        if (ev == DET_EV_DROP) res.drops++;
        if (ev == DET_EV_BORDERLINE) res.borderline++;
        if (ev == DET_EV_CONFIRMED) {
            res.confirmed++;
            res.confirm_delay_us = d.crash.confirm_ts_us - d.crash.impact_ts_us;
            res.kind = d.crash.kind;
        }
    }
    return res;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void test_scenarios(const char *dir)
{
    printf("[detector] scenario runs from %s\n", dir);
    char path[1024];
    snprintf(path, sizeof path, "%s/manifest.txt", dir);
    FILE *m = fopen(path, "r");
    CHECK(m != NULL, "open %s (run: python tools/scenario_gen.py batch ...)", path);
    if (!m) return;

    static const char *names[] = {
        "normal", "pothole", "hard_brake", "parking_drop", "crash",
        "speed_hump", "rough_road", "frontal_collision"
    };
    enum { NS = 8 };
    int runs[NS] = {0}, alarms[NS] = {0}, impacts[NS] = {0};
    enum { MAX_DELAYS = 8192 };              /* room for --per-scenario up to 4096 */
    static uint64_t delays[MAX_DELAYS];
    int nd = 0, nconfirmed = 0;
    char file[256], scen[64];

    while (fscanf(m, "%255s %63s", file, scen) == 2) {
        int si = -1;
        for (int i = 0; i < NS; i++) if (strcmp(scen, names[i]) == 0) si = i;
        if (si < 0) continue;
        snprintf(path, sizeof path, "%s/%s", dir, file);
        int n = load_csv(path, g_rows, MAX_ROWS);
        CHECK(n > 0, "load %s", path);
        if (n <= 0) continue;

        run_result_t r = run_detector(g_rows, n, 0);
        run_result_t rs = run_detector(g_rows, n, 1);
        CHECK(r.signature == rs.signature, "%s: result changed when flags scrambled (detector must not read flags)", file);

        runs[si]++;
        impacts[si] += r.impacts;
        int alarmed = r.confirmed > 0 || r.borderline > 0;
        if (alarmed) alarms[si]++;
        int is_fall = strcmp(scen, "crash") == 0, is_frontal = strcmp(scen, "frontal_collision") == 0;
        if (is_fall || is_frontal) {
            CHECK(r.confirmed == 1, "%s: crash not confirmed (confirmed=%d borderline=%d impacts=%d)",
                file, r.confirmed, r.borderline, r.impacts);
            CHECK(r.kind == (is_fall ? DET_KIND_FALL : DET_KIND_COLLISION),
                "%s: wrong kind %d", file, (int)r.kind);
            if (r.confirmed) {
                nconfirmed++;
                if (nd < MAX_DELAYS) delays[nd++] = r.confirm_delay_us;
            }
        } else {
            CHECK(!alarmed, "%s: FALSE ALARM on %s (confirmed=%d borderline=%d)", file, scen, r.confirmed, r.borderline);
        }
    }
    fclose(m);

    printf("  %-13s %5s %7s %13s\n", "scenario", "runs", "alarms", "impact-cands");
    for (int i = 0; i < NS; i++)
        if (runs[i]) printf("  %-13s %5d %7d %13d\n", names[i], runs[i], alarms[i], impacts[i]);
    if (nd) {
        qsort(delays, (size_t)nd, sizeof delays[0], cmp_u64);
        printf("  confirmation delay (last impact -> CONFIRMED): median %.2f s, p95 %.2f s, max %.2f s\n",
            (double)delays[nd / 2] / 1e6, (double)delays[(nd * 95) / 100] / 1e6, (double)delays[nd - 1] / 1e6);
        if (nd < nconfirmed)
            printf("  (delay stats cover the first %d of %d confirmed crashes)\n", nd, nconfirmed);
    }
}

static void test_ecall(void)
{
    printf("[ecall] countdown / dispatch / cancel\n");
    ecall_t e;
    ecall_init(&e, NULL);
    CHECK(ecall_cancel(&e, 0) == 0, "nothing to cancel in NORMAL");

    /* pothole: impact candidate, then cleared */
    CHECK(ecall_on_detector(&e, DET_EV_IMPACT, DET_KIND_NONE, 0) == EC_CHANGED && e.state == EC_IMPACT, "IMPACT");
    CHECK(ecall_cancel(&e, 0) == 0 && e.state == EC_IMPACT, "I'M OK during IMPACT does nothing");
    CHECK(ecall_on_detector(&e, DET_EV_CLEARED, DET_KIND_NONE, 0) == EC_CHANGED && e.state == EC_NORMAL, "CLEARED");

    /* confirmed fall: 30 s countdown, then dispatch */
    unsigned f = ecall_on_detector(&e, DET_EV_CONFIRMED, DET_KIND_FALL, 1000);
    CHECK(f == (EC_CHANGED | EC_FREEZE) && e.state == EC_COUNTDOWN, "CONFIRMED starts countdown + freeze");
    CHECK(ecall_countdown_s(&e, 1000) == 30, "30 s countdown");
    CHECK(ecall_countdown_s(&e, 30999) == 1, "rounds up to 1 s");
    CHECK(ecall_on_detector(&e, DET_EV_CONFIRMED, DET_KIND_FALL, 2000) == 0, "no double trigger");
    CHECK(ecall_tick(&e, 30999) == 0 && e.state == EC_COUNTDOWN, "not yet");
    CHECK(ecall_tick(&e, 31000) == (EC_CHANGED | EC_DISPATCH) && e.state == EC_DISPATCHED, "dispatch at 30 s");
    CHECK(ecall_tick(&e, 40000) == 0, "dispatch only once");

    /* rider OK after dispatch: cancelled, then back to NORMAL with a detector reset */
    CHECK(ecall_cancel(&e, 32000) == EC_CHANGED && e.state == EC_CANCELLED, "cancel after dispatch");
    CHECK(ecall_tick(&e, 36999) == 0 && e.state == EC_CANCELLED, "hold CANCELLED 5 s");
    CHECK(ecall_tick(&e, 37000) == (EC_CHANGED | EC_RESET_DET) && e.state == EC_NORMAL, "back to NORMAL");

    /* borderline: 60 s, cancelled in time -> never dispatched */
    CHECK(ecall_on_detector(&e, DET_EV_BORDERLINE, DET_KIND_BORDERLINE, 0) == (EC_CHANGED | EC_FREEZE), "BORDERLINE");
    CHECK(ecall_countdown_s(&e, 0) == 60 && e.kind == DET_KIND_BORDERLINE, "60 s for borderline");
    CHECK(ecall_cancel(&e, 10000) == EC_CHANGED, "cancel in countdown");
    CHECK((ecall_tick(&e, 60000) & EC_DISPATCH) == 0, "cancelled crash never dispatches");
    CHECK(ecall_countdown_s(&e, 12000) == 0, "no countdown while cancelled");
    CHECK(ecall_on_detector(&e, DET_EV_DROP, DET_KIND_NONE, 0) == 0, "DROP never alarms");
}

/* Integration: ring + detector + seal, exactly the recorder's path on QNX. */
static void test_record_pipeline(const char *dir, const char *outdir)
{
    printf("[pipeline] crash -> ring -> detector -> sealed black box\n");
    char path[1024];
    snprintf(path, sizeof path, "%s/crash_000.csv", dir);
    int n = load_csv(path, g_rows, MAX_ROWS);
    CHECK(n > 0, "load %s", path);
    if (n <= 0) return;

    ring_init(&g_ring);
    detector_t d;
    det_init(&d, NULL);
    int64_t impact_seq = -1;
    for (int i = 0; i < n; i++) {
        uint64_t seq = ring_push(&g_ring, &g_rows[i], (uint64_t)i);
        if (det_step(&d, &g_rows[i], seq) == DET_EV_CONFIRMED) impact_seq = (int64_t)d.crash.impact_seq;
    }
    CHECK(impact_seq >= 0, "crash confirmed");
    if (impact_seq < 0) return;

    uint64_t head = ring_head(&g_ring);
    uint64_t first = (uint64_t)impact_seq > 1000 ? (uint64_t)impact_seq - 1000 : 0;   /* 10 s before */
    uint64_t last = (uint64_t)impact_seq + 500;                                         /* 5 s after   */
    if (last > head) last = head;
    uint32_t count = (uint32_t)(last - first);

    static ring_entry_t win[RING_SLOTS];
    static rider_sample_t samples[RING_SLOTS];
    CHECK(ring_copy(&g_ring, first, count, win) == RING_OK, "copy window");
    for (uint32_t i = 0; i < count; i++) samples[i] = win[i].s;

    size_t sz = rcl_file_size(count);
    uint8_t *buf = malloc(sz);
    uint8_t h[32];
    CHECK(buf != NULL, "alloc");
    if (!buf) return;
    CHECK(rcl_seal(TEST_KEY, TEST_KEY_LEN, samples, count, (uint64_t)impact_seq, 0, buf, sz, h) == RCL_OK, "seal");

    snprintf(path, sizeof path, "%s/sample.rcl", outdir);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL, "write %s", path);
    if (f) {
        fwrite(buf, 1, sz, f);
        fclose(f);
    }
    char hx[65];
    to_hex(h, 32, hx);
    snprintf(path, sizeof path, "%s/sample.head", outdir);
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "%s\n", hx);
        fclose(f);
    }
    printf("  sealed %u records around impact seq %" PRId64 " (%.1f KB), head %.16s...\n",
           count, impact_seq, (double)sz / 1024.0, hx);
    free(buf);
}

int main(int argc, char **argv)
{
    const char *data = argc > 1 ? argv[1] : "tests/data";
    const char *out = argc > 2 ? argv[2] : "tests/out";

    test_proto();
    test_sha256();
    test_hmac();
    test_ring();
    test_ring_concurrent();
    test_hashchain();
    test_ecall();
    test_scenarios(data);
    test_record_pipeline(data, out);

    printf("\n%s: %d passed, %d failed\n", g_fail ? "FAILED" : "ALL TESTS PASSED", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
