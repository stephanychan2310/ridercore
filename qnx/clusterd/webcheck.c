/* webcheck.c - see webcheck.h. Pure C plus inet_pton, so it builds for QNX and the host. */
#include "webcheck.h"

#include <string.h>
#include <strings.h>
#ifdef _WIN32
#include <ws2tcpip.h>                            /* host test build on Windows */
#else
#include <sys/socket.h>
#include <arpa/inet.h>
#endif

int rc_has_header(const char *req, const char *name)
{
    size_t len = strlen(name);
    const char *end = strstr(req, "\r\n\r\n");
    if (!end) return 0;                          /* headers not finished */
    for (const char *p = strstr(req, "\r\n"); p && p < end; p = strstr(p + 2, "\r\n"))
        if (!strncasecmp(p + 2, name, len)) return 1;
    return 0;
}

int rc_host_ok(const char *req)
{
    const char *end = strstr(req, "\r\n\r\n"), *val = NULL;
    if (!end) return 0;                          /* headers not finished */
    for (const char *p = strstr(req, "\r\n"); p && p < end; p = strstr(p + 2, "\r\n"))
        if (!strncasecmp(p + 2, "Host:", 5)) {
            if (val) return 0;                   /* duplicate */
            val = p + 7;
        }
    if (!val) return 0;                          /* missing */
    while (*val == ' ' || *val == '\t') val++;
    size_t n = strcspn(val, "\r\n");
    char host[96];
    if (n == 0 || n >= sizeof host) return 0;
    memcpy(host, val, n);
    while (n && (host[n - 1] == ' ' || host[n - 1] == '\t')) n--;
    host[n] = '\0';

    char *name = host, *port = NULL;
    if (host[0] == '[') {                        /* [IPv6]:port */
        char *rb = strchr(host, ']');
        if (!rb || (rb[1] && rb[1] != ':')) return 0;
        if (rb[1] == ':') port = rb + 2;
        *rb = '\0';
        name = host + 1;
    } else if ((port = strchr(host, ':')) != NULL) {
        *port++ = '\0';
    }
    if (port) {
        size_t pl = strlen(port);
        if (pl == 0 || pl > 5 || strspn(port, "0123456789") != pl) return 0;
        long pn = 0;
        for (const char *d = port; *d; d++) pn = pn * 10 + (*d - '0');
        if (pn < 1 || pn > 65535) return 0;      /* a real TCP port */
    }
    unsigned char ip[16];
    if (host[0] == '[') return inet_pton(AF_INET6, name, ip) == 1;
    return !strcasecmp(name, "localhost") || inet_pton(AF_INET, name, ip) == 1;
}

const char *rc_safe_filename(const char *path, size_t cap)
{
    static const char ok[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-";
    if (!memchr(path, '\0', cap)) return "";     /* not terminated: don't scan past it */
    const char *f = strrchr(path, '/');
    f = f ? f + 1 : path;
    size_t n = strlen(f);
    return n && strspn(f, ok) == n ? f : "";
}

double rc_finite(double x)
{
    /* x - x is 0 for every finite x and NaN for NaN or +-Inf. (MinGW's isfinite macro
     * narrows to float under -Wconversion, so it can't be used in the host build.) */
    return x - x == 0.0 ? x : 0.0;
}
