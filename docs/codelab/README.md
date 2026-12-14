# Build a self-healing, priority-isolated real-time service on QNX 8

In about 30 minutes you'll build a small real-time service on QNX 8.0, one feature at a time:

1. **Message passing that can't hang:** `MsgSend`/`MsgReceive` with a 100 ms kernel timeout.
2. **One thread, three jobs:** messages, a `/dev/demo` stats file and a 10 ms timer, all in one dispatch loop.
3. **Self-healing:** a watchdog restarts the server within milliseconds when it dies and about a second when it hangs; the client reconnects by itself.
4. **Priority isolation:** a program spinning on every core can't starve the server. Then you'll trigger a priority inversion on purpose and fix it with one channel flag.

```
                    MsgSend (times out after 100 ms)
  step1_ipc client ─────────────────────────────────►  step2_resmgr  (SCHED_FIFO 20)
                                                        ├─ /dev/name/local/codelab_demo
  cat /dev/demo ───────────── read() ────────────────► ├─ /dev/demo
                                                        └─ 10 ms timer pulse → heartbeat
  step3_watchdog (SCHED_FIFO 30) ── posix_spawn ──────►       │
        ▲  SIGCHLD when it dies                               │
        └──────── /dev/shmem/demo_health ◄────────────────────┘ heartbeat stops when it hangs

  step4_hog: one thread per core at SCHED_RR 5
```

Each step has its own C file, so you never hand-edit code between steps, and nothing needs libraries beyond QNX's own.

## Setup

- **You need:** QNX SDP 8.0 (for `qcc`); a QNX 8.0 x86_64 target (a virtual machine is fine); SSH access as a normal user plus the root password, because real-time priorities and `/dev` entries need root (every program says `run as root (type su first)` if you forget); and three terminals on the target, called T1, T2 and T3 below.
- **Build:** load the QNX environment (`qnxsdp-env.bat` on Windows, `source qnxsdp-env.sh` on Linux or macOS), then in this folder:

  ```
  build.cmd          # Windows
  make               # Linux / macOS
  ```

- **Copy:** `scp build/* <user>@<target>:/tmp/`, then run `su` and `cd /tmp` in each terminal.

---

## Step 1: Message passing that can't hang

[`step1_ipc.c`](step1_ipc.c) holds both a server and a client.

**The server** registers `/dev/name/local/codelab_demo` with `name_attach()` and loops on `MsgReceive()`. Three kinds of message arrive, and a QNX server must handle all three:

- **Pulses** (`rcvid == 0`): when a client exits, the kernel sends `_PULSE_CODE_DISCONNECT`; call `ConnectDetach()`. Never `MsgReply()` to a pulse.
- **`_IO_CONNECT`**: the handshake `name_open()` sends first. Reply `EOK`, or `name_open()` fails.
- **Your own messages**: types must start above `_IO_MAX`, since the range below is QNX's I/O messages (`DEMO_MSG_PING` is `_IO_MAX + 1` in `common.h`).

**The client** sends 10 requests a second. Before each `MsgSend()` it calls `TimerTimeout()`, which arms a kernel timeout for that one call. After 100 ms with no answer, `MsgSend()` returns `ETIMEDOUT`, and the client reconnects on its next try, so a stuck server can't hold a request for more than 100 ms. (`name_open()` has no such timeout: reconnecting to a frozen server waits until step 3's watchdog replaces it.)

```
T1# ./step1_ipc server
T2# ./step1_ipc client
```

```
client: connected
client: #1 answered by pid 1847320 (its reply #1) in 10 us
client: #2 answered by pid 1847320 (its reply #2) in 20 us
```

Restart the server with `-s`, which is busy for 300 ms before every `MsgReceive()`:

```
T1# ./step1_ipc server -s
```

```
client: connected
client: #1 answered by pid 4223002 (its reply #1) in 12 us
client: #2 TIMEOUT after 100 ms
client: connected
client: #3 TIMEOUT after 101 ms
client: connected
```

The server is busy *before* `MsgReceive()` on purpose. A request the server hasn't received yet is simply withdrawn when the timeout fires. Once it has been received, the client stays blocked until the server replies: `name_attach()` creates its channel with `_NTO_CHF_UNBLOCK`, so the timeout only sends the server an unblock pulse. A server that sleeps *after* receiving answers every request in about 300 ms, and the client never sees `TIMEOUT`.

**Checkpoint:** every request is answered or given up on within 100 ms. Stop both with Ctrl+C.

---

## Step 2: One thread, three jobs

[`step2_resmgr.c`](step2_resmgr.c) is the final server. Instead of a hand-written `MsgReceive()` loop it uses QNX's **dispatch layer**: register a handler per kind of message, and one `dispatch_block()` + `dispatch_handler()` loop calls the right one. Everything runs on one thread, so there are no races and no locks.

| Job | Registered with | What it does |
|---|---|---|
| Answer `DEMO_MSG_PING` | `name_attach(dpp, …)` + `message_attach()` | Same name and messages as step 1, so its client works unchanged. Dispatch handles `_IO_CONNECT` and disconnects. |
| Publish `/dev/demo` | `resmgr_attach()` + a custom `io_read` | A **resource manager**: `cat /dev/demo` shows live stats. Created `0400`, root-only; `0444` would let every user read it. |
| 10 ms timer | `pulse_attach()` + `timer_create()` | A pulse to the server's own channel. Each tick records how late it was and updates step 3's heartbeat. |

**End of file:** `cat` reads again after getting the text and expects 0 bytes. The text is under 512 bytes, so `io_read` formats it only at offset 0 and answers later reads with 0 bytes; re-formatting could hand `cat` a stray byte if a number grew a digit. Larger output needs a snapshot per open file (per OCB).

```
T1# ./step2_resmgr
T2# ./step1_ipc client
T3# cat /dev/demo
```

```
pid            1904664
requests       30
timer late us  p50 0  p99 2121  max 5220   (last 405 ticks of 10 ms)
slowest work   0 us
heartbeat      off (no watchdog)
```

**Checkpoint:** the step 1 client talks to the new server, and `requests` goes up each time you `cat`. `timer late us` is how late each 10 ms tick was handled. All output here comes from a QNX 8.0 VMware virtual machine, which adds its own scheduling delays, so expect different numbers on other targets. Leave T2's client running; stop the server with Ctrl+C.

---

## Step 3: Self-healing

[`step3_watchdog.c`](step3_watchdog.c) runs at `SCHED_FIFO 30`, above the server, starts it with `posix_spawn()`, and catches both ways a process fails:

- **It dies** (crash, `slay`, `SIGKILL`): the kernel sends `SIGCHLD` at once. The watchdog waits with `sigtimedwait()` rather than a signal handler, reaps with `waitpid()` and restarts within milliseconds.
- **It hangs** (endless loop, deadlock, `kill -STOP`): no signal arrives. Instead the server adds 1 to a counter in `/dev/shmem/demo_health` every 10 ms; if it stalls for 1 s, the watchdog `SIGKILL`s the server and the `SIGCHLD` path restarts it. A shorter window would risk killing a server that was only briefly busy.

Worth copying: the heartbeat page is created `0600` after `shm_unlink()` (`shm_open()` never changes an existing object's mode); the server is spawned with the signal mask cleared (`posix_spawnattr_setsigmask`), or it would inherit a blocked `SIGTERM`; and Ctrl+C kills the server and removes the page.

T2's client should still be running:

```
T1# ./step3_watchdog ./step2_resmgr
T3# slay step2_resmgr
T3# kill -STOP <pid>      # the new pid the watchdog printed
```

```
watchdog: started ./step2_resmgr as pid 1957915
watchdog: pid 1957915 killed by signal 15, restarting
watchdog: started ./step2_resmgr as pid 1966108
watchdog: pid 1966108 healthy, 28 ms after the old one went down
watchdog: no heartbeat for 1012 ms: pid 1966108 is hung, killing it
watchdog: pid 1966108 killed by signal 9, restarting
watchdog: started ./step2_resmgr as pid 2015259
watchdog: pid 2015259 healthy, 20 ms after the old one went down
```

In T2 the client reconnects to the restarted server, and while the server is frozen its requests time out after 100 ms:

```
client: connected
client: #52 answered by pid 1966108 (its reply #1) in 17 us
...
client: #72 TIMEOUT after 100 ms
client: connected
client: #73 TIMEOUT after 100 ms
```

**Checkpoint:** a killed server is back within milliseconds, a frozen one within about a second, and the client recovers both times. `cat /dev/demo` now shows `heartbeat on (watchdog found)`. Leave everything running.

---

## Step 4: Priority isolation

[`step4_hog.c`](step4_hog.c) `hog` starts one spinning thread per core at `SCHED_RR 5`, below the server (20), the watchdog (30) and your shell (10). On QNX a ready thread always runs before any lower-priority one, so the hog only gets CPU time nobody above it wants.

```
T3# ./step4_hog hog 10 &
T3# cat /dev/demo
```

```
timer late us  p50 418  p99 2205  max 4888   (last 501 ticks of 10 ms)
```

**Checkpoint:** every core is at 100%, yet the timer keeps firing every 10 ms and your shell still responds. On our VM the worst cases barely moved (p99 2121 → 2205 µs), while the median rose from 0 to 0.4 ms.

### When priority inheritance gets in the way

A QNX server normally runs each request **at the priority of the client that sent it**. Usually that's right: a low-priority client can't make the server crowd out more important work. But a single-threaded server with deadlines of its own becomes low priority too, so anything in between can stall it. `./step4_hog invert` shows this:

1. It drops itself to `SCHED_RR 4` and starts the hog threads, which sleep 20 ms first.
2. In those 20 ms it asks the server for 100 ms of busy work.
3. The server runs the request at priority 4; the hog wakes at 5 on every core, and the server can't run until it stops. The server times its own work and sends the time back.

First stop the watchdog (T1) and the client (T2). The watchdog would kill the stalled server after 1 s (a priority inversion can look like a hang), and the priority-10 client waiting on the server would lift it above the hog and hide the effect. `cat /dev/demo` does the same, so read it only after `invert` finishes. Start the server with `-n` (no timer) too: its 10 ms timer pulse is sent at priority 20, and the kernel raises a busy server to the priority of a pulse waiting for it, which would end the stall within one tick.

```
T1# ./step2_resmgr -n
T3# ./step4_hog invert
```

```
invert: a priority-4 client asked for 100 ms of work; the server took 3019 ms to do it
invert: the server ran at the client's priority, so the priority-5 hog stalled it
```

Now restart the server with `-F`, so every request runs at the server's own priority:

```
T1# ./step2_resmgr -F -n
T3# ./step4_hog invert
```

```
invert: a priority-4 client asked for 100 ms of work; the server took 100 ms to do it
invert: the server kept its own priority, so the hog could not get in the way
```

`dispatch_create()` makes its channel without that flag, so with `-F` the server creates the channel itself and hands it over. Keep `_NTO_CHF_UNBLOCK` and `_NTO_CHF_DISCONNECT`: the resource-manager layer needs them for cancelled requests and departing clients.

```c
int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
dispatch_t *dpp = dispatch_create_channel(chid, 0);
```

**Checkpoint:** without `-F` the work stalls for as long as the hog runs; with `-F` it takes its 100 ms. Leave inheritance on for a server that only serves clients; use a fixed priority, or a separate thread for requests, when the server has its own deadlines.

---

## Clean up

Ctrl+C every program. If you stopped the watchdog with `kill -9`, also run `rm /dev/shmem/demo_health`.

## What you built

| Feature | QNX calls | File |
|---|---|---|
| Messages that can't hang | `name_attach`, `MsgReceive`, `_IO_CONNECT`, disconnect pulses, `TimerTimeout` | `step1_ipc.c` |
| Device file and event loop | `resmgr_attach`, `iofunc_*`, `dispatch_create`, `message_attach`, `pulse_attach`, `timer_create` | `step2_resmgr.c` |
| Self-healing | `posix_spawn`, `SIGCHLD` + `sigtimedwait`, heartbeat in `shm_open` | `step3_watchdog.c` |
| Priority isolation | `SCHED_FIFO` / `SCHED_RR`, priority inheritance, `_NTO_CHF_FIXED_PRIORITY` | `step4_hog.c` |

[RiderCore](../../README.md), the project this codelab comes from, uses the same pieces at full size: six processes, a `/dev/rider` resource manager, a supervisor that restarts a killed process in about 0.2 s, and a black box that seals itself even when the detector dies.

## Troubleshooting

| You see | Fix |
|---|---|
| `run as root (type su first)` | `su`, then run it again |
| `name_attach (already running?)` | Another server holds the name: `slay step1_ipc step2_resmgr` |
| `client: no server yet (No such file or directory)` | Start a server in T1; the client connects by itself |
| `cat: /dev/demo: No such file or directory` | Only `step2_resmgr` creates it, not step 1's server |
| `heartbeat off (no watchdog)` | Expected in step 2; start it through `step3_watchdog` |
