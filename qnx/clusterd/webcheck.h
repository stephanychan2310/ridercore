/* webcheck.h - clusterd's request and output checks. No QNX calls, so the host test
 * suite (tests/test_web.c) runs exactly this code on Windows and Linux. */
#ifndef RC_WEBCHECK_H
#define RC_WEBCHECK_H

#include <stddef.h>

/* 1 if the request headers contain a header called name (e.g. "X-RiderCore:"),
 * case-insensitive, before the blank line that ends the headers. */
int rc_has_header(const char *req, const char *name);

/* 1 if there is exactly one Host header and it names "localhost" or an IP literal
 * (strict inet_pton), with an optional numeric port. Stops DNS rebinding. */
int rc_host_ok(const char *req);

/* The file name part of path if it is NUL-terminated within cap bytes and only
 * [A-Za-z0-9._-]; otherwise "". Safe to put inside a JSON string. */
const char *rc_safe_filename(const char *path, size_t cap);

/* x, or 0 if x is NaN or infinite (JSON has neither). */
double rc_finite(double x);

#endif
