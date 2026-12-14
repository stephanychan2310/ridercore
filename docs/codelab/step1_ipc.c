/* step1_ipc.c - QNX message passing: a server and a client that can never hang.
 *   ./step1_ipc server [-s]     -s: busy 300 ms before each receive (to see the timeout)
 *   ./step1_ipc client          10 requests a second; reconnects by itself
 * The client also talks to the step 2 server, which uses the same name and messages. */
#include <sys/dispatch.h>
#include <time.h>

#include "common.h"

#define CLIENT_TIMEOUT_MS 100u

static int server(int slow)
{
    name_attach_t *att = name_attach(NULL, DEMO_NAME, 0);
    if (!att) { perror("name_attach (already running?)"); return 1; }
    printf("server: pid %d, listening as /dev/name/local/%s%s\n", getpid(), DEMO_NAME,
           slow ? ", busy for 300 ms before each receive" : "");
    uint64_t served = 0;

    for (;;) {
        union {
            uint16_t        type;
            struct _pulse   pulse;
            demo_req_t      req;
        } m;
        struct _msg_info info;
        /* -s: busy elsewhere before each receive, so requests wait SEND-blocked and the
         * client's timeout can withdraw them. (Sleeping after the receive would not: the
         * name_attach() channel has _NTO_CHF_UNBLOCK, so a received client stays blocked
         * until we reply, and its timeout only sends us an unblock pulse.) */
        if (slow) usleep(300 * 1000);
        rcvid_t rcvid = MsgReceive(att->chid, &m, sizeof m, &info);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            perror("MsgReceive");
            return 1;
        }

        if (rcvid == 0) {                                   /* a pulse: no one to reply to */
            if (m.pulse.code == _PULSE_CODE_DISCONNECT) {   /* a client went away */
                ConnectDetach(m.pulse.scoid);
                printf("server: a client disconnected\n");
            }
            continue;
        }
        if (info.msglen < (ssize_t)sizeof m.type) { MsgError(rcvid, EBADMSG); continue; }
        if (m.type == _IO_CONNECT) {                        /* name_open()'s handshake */
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (m.type != DEMO_MSG_PING || info.msglen < (ssize_t)sizeof m.req) {
            MsgError(rcvid, ENOSYS);                        /* every other _IO_* message */
            continue;
        }

        demo_reply_t r = {.seq = m.req.seq, .server_pid = getpid(), .served = ++served};
        MsgReply(rcvid, EOK, &r, sizeof r);
    }
}

/* MsgSend that gives up after CLIENT_TIMEOUT_MS: TimerTimeout() arms a kernel timeout for
 * the next blocking call only, covering both the SEND and the REPLY wait. */
static int send_timed(int coid, const demo_req_t *req, demo_reply_t *reply)
{
    uint64_t ns = CLIENT_TIMEOUT_MS * 1000000ull;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
    return (int)MsgSend(coid, req, sizeof *req, reply, sizeof *reply);
}

static _Noreturn void client(void)
{
    int coid = -1;
    uint32_t seq = 0;
    for (;; usleep(100 * 1000)) {
        if (coid == -1) {
            coid = name_open(DEMO_NAME, 0);
            if (coid == -1) { printf("client: no server yet (%s)\n", strerror(errno)); continue; }
            printf("client: connected\n");
        }
        demo_req_t req = {.type = DEMO_MSG_PING, .seq = ++seq};
        demo_reply_t r;
        uint64_t t0 = now_us();
        if (send_timed(coid, &req, &r) == -1) {
            printf("client: #%u %s after %llu ms\n", seq, errno == ETIMEDOUT ? "TIMEOUT" : strerror(errno),
                   (unsigned long long)((now_us() - t0) / 1000u));
            name_close(coid);                               /* reconnect on the next round */
            coid = -1;
            continue;
        }
        printf("client: #%u answered by pid %d (its reply #%llu) in %llu us\n", r.seq, (int)r.server_pid,
               (unsigned long long)r.served, (unsigned long long)(now_us() - t0));
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 2 && !strcmp(argv[1], "server")) {
        need_root("step1_ipc");
        return server(argc >= 3 && !strcmp(argv[2], "-s"));
    }
    if (argc >= 2 && !strcmp(argv[1], "client")) client();
    fprintf(stderr, "usage: step1_ipc server [-s] | client\n");
    return 2;
}
