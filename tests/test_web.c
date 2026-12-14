/* test_web.c - host tests for clusterd's request and output checks (qnx/clusterd/webcheck.c).
 * The same file is linked into clusterd on QNX, so these cases test the shipped code.
 *   mingw32-make -f tests/Makefile.host test     (Linux: make -f ...) */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "webcheck.h"

static int fails, total;

static void expect(int got, int want, const char *what)
{
    total++;
    if (got != want) { printf("FAIL  %s  (got %d, want %d)\n", what, got, want); fails++; }
}

static void host_cases(void)
{
    static const struct { const char *line; int want; } t[] = {
        /* allowed: localhost or an IP literal, optional numeric port */
        {"Host: 127.0.0.1:8080", 1}, {"Host: localhost:8080", 1}, {"Host: LOCALHOST", 1},
        {"Host: [::1]:8080", 1}, {"Host: 192.0.2.10:8080", 1}, {"Host: 198.51.100.7", 1},
        {"Host:   localhost:8080  ", 1},
        /* DNS rebinding: any real hostname, including look-alikes */
        {"Host: localhost.evil.com:8080", 0}, {"Host: 127.0.0.1.evil.com", 0},
        {"Host: 127.0.0.1.nip.io", 0}, {"Host: evil.com", 0},
        /* malformed ports, brackets and addresses */
        {"Host: localhost:", 0}, {"Host: localhost:80a", 0}, {"Host: localhost:123456", 0},
        {"Host: [::1]x", 0}, {"Host: [nothex]:80", 0}, {"Host: 127.1", 0}, {"Host: ", 0},
        /* port range 1..65535 */
        {"Host: localhost:1", 1}, {"Host: localhost:65535", 1}, {"Host: [::1]:65535", 1},
        {"Host: localhost:0", 0}, {"Host: localhost:65536", 0}, {"Host: 127.0.0.1:99999", 0},
        {"Host: [::1]:0", 0},
    };
    char req[256];
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        snprintf(req, sizeof req, "GET / HTTP/1.1\r\n%s\r\nAccept: */*\r\n\r\n", t[i].line);
        expect(rc_host_ok(req), t[i].want, t[i].line);
    }
    expect(rc_host_ok("GET / HTTP/1.1\r\nAccept: */*\r\n\r\n"), 0, "Host missing");
    expect(rc_host_ok("GET / HTTP/1.1\r\nHost: localhost\r\nHost: evil.com\r\n\r\n"), 0, "Host duplicated");
    expect(rc_host_ok("GET / HTTP/1.1\r\nHost: evil.com\r\nHost: localhost\r\n\r\n"), 0, "Host duplicated, good one last");
    expect(rc_host_ok("GET / HTTP/1.1\r\nAccept: */*\r\n\r\nHost: localhost"), 0, "Host only in the body");
    expect(rc_host_ok("GET / HTTP/1.1\r\nHost: localhost\r\n"), 0, "Host, headers not finished");
}

static void header_cases(void)
{
    const char *h = "X-RiderCore:";
    expect(rc_has_header("POST /api/cancel HTTP/1.1\r\nHost: localhost\r\nX-RiderCore: 1\r\n\r\n", h), 1, "X-RiderCore present");
    expect(rc_has_header("POST /api/cancel HTTP/1.1\r\nHost: localhost\r\nx-ridercore: 1\r\n\r\n", h), 1, "X-RiderCore any case");
    expect(rc_has_header("POST /api/cancel HTTP/1.1\r\nHost: localhost\r\n\r\n", h), 0, "X-RiderCore absent");
    expect(rc_has_header("POST /api/cancel HTTP/1.1\r\nHost: localhost\r\n\r\nX-RiderCore: 1", h), 0, "X-RiderCore only in the body");
    expect(rc_has_header("POST /api/cancel HTTP/1.1\r\nHost: localhost\r\nX-Other: X-RiderCore: 1\r\n\r\n", h), 0, "X-RiderCore inside another header");
    expect(rc_has_header("POST /api/cancel HTTP/1.1\r\nX-RiderCore: 1\r\n", h), 0, "X-RiderCore, headers not finished");
}

static void filename_cases(void)
{
    char p[64];
    expect(!strcmp(rc_safe_filename("/data/ridercore/crash_0001.rcl", 64), "crash_0001.rcl"), 1, "plain log path");
    expect(!strcmp(rc_safe_filename("crash-2.rcl", 64), "crash-2.rcl"), 1, "bare file name");
    expect(*rc_safe_filename("/data/x\".rcl", 64), 0, "quote in name");
    expect(*rc_safe_filename("/data/a<b>.rcl", 64), 0, "angle brackets in name");
    expect(*rc_safe_filename("/data/a\\b.rcl", 64), 0, "backslash in name");
    expect(*rc_safe_filename("/data/ridercore/", 64), 0, "empty name");
    memset(p, 'a', sizeof p);                      /* not NUL-terminated within cap */
    expect(*rc_safe_filename(p, sizeof p), 0, "unterminated path");
}

static void finite_cases(void)
{
    expect(rc_finite(12.5) == 12.5, 1, "finite value kept");
    expect(rc_finite((double)NAN) == 0.0, 1, "NaN becomes 0");
    expect(rc_finite((double)INFINITY) == 0.0, 1, "+Inf becomes 0");
    expect(rc_finite(-(double)INFINITY) == 0.0, 1, "-Inf becomes 0");
}

int main(void)
{
    host_cases();
    header_cases();
    filename_cases();
    finite_cases();
    if (fails) { printf("WEB CHECKS: %d of %d FAILED\n", fails, total); return 1; }
    printf("WEB CHECKS PASSED: %d cases (Host, X-RiderCore, file name, NaN/Inf).\n", total);
    return 0;
}
