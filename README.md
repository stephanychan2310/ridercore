# RiderCore

**A real-time safety computer for motorcycles and e-trikes, built on QNX 8.0.**

RiderCore detects a crash, calls for help if the rider doesn't respond, and seals a tamper-evident black-box record of the moments around it. Each job runs in its own QNX process, so one failing part can't take safety down with it.

## Why

In the Philippines and most of Southeast Asia, two- and three-wheelers make up most of the traffic and a large share of road deaths, yet almost none of them have a safety computer. A rider who crashes alone at night may lie there for a long time before anyone calls for help, and afterwards nobody has trustworthy data about what happened.

Philippine roads are full of speed humps, potholes and rough patches, so RiderCore is tested against all of them: a safety system that cries wolf on every bump gets switched off.

## Architecture

```
Host (Windows)                         QNX 8.0 VM (x86_64)
--------------                         ---------------------------------------------
Godot rider sim  --UDP 100 Hz-->  sensord  (prio 45: resource manager /dev/rider,
  or scenario_gen.py                         writes the lock-free shared ring)
                                       |  shared ring + pulses
                                       v
                                  crashd   (prio 50: detector, eCall countdown,
                                       ^              SENSOR LOST watchdog)
              SEAL_DONE, GET_STATE     |   STATE_CHANGED events
                                  recorder (prio 40: HMAC-chained black box)

Browser  <--HTTP + SSE :8080--    clusterd (prio 9 RR, below the shell: dashboard;
                                            timed GET_STATE to crashd 10x/s)
                                  navmedia (prio 5 RR: stand-in navigation/music)
                                  supervisor (prio 55: restarts dead or hung processes)
```

clusterd and recorder each send their requests *up* to crashd; crashd never waits on either of them.

Design rule: **send up, reply down**. A process only ever blocks on a higher-priority one, so a stuck lower-priority process can't stall crash detection.

## Repo layout

| Path | What |
|---|---|
| `common/rider_proto.h` | 64-byte sensor packet, shared by C, Python and Godot |
| `core/` | Pure C, no OS calls: detector, eCall state machine, lock-free ring, SHA-256, HMAC, hash chain |
| `qnx/` | QNX programs (all QNX APIs live here) |
| `sim/` | Godot 4 rider simulator |
| `web/` | Dashboard: HTML, JavaScript and pre-built Tailwind CSS (works offline) |
| `tools/` | Scenario generator, UDP listener, black-box verifier, key generator |
| `tests/` | Host test suite (Windows or Linux) |

## Where QNX is used

| QNX feature | File / function |
|---|---|
| Resource manager `/dev/rider` (`resmgr_attach`, `dispatch_*`, `iofunc_*`, custom `io_read`) | `qnx/sensord/sensord.c`: `run_resmgr`, `io_read`, `format_status` |
| `SCHED_FIFO` real-time threads (55 supervisor, 50 detection, 45 intake, 40 recorder) and `SCHED_RR` non-safety work below the shell (10): 9 dashboard, 5 navigation/music | `sensord.c`: `main`; `qnx/common/rcutil.h`: `rc_set_fifo`, `rc_set_sched` |
| `shm_open` + `mmap` lock-free shared ring, read-only readers, restart recovery | `sensord.c`: `ring_open`; `core/ring.c`; `rcutil.h`: `rc_ring_open_ro` |
| `ClockCycles()` receive timestamps and latency, `SYSPAGE_ENTRY(qtime)` | `sensord.c`: `udp_thread`; `qnx/crashd/crashd.c`: `process_ring` |
| `name_attach` server, `MsgReceive` loop, `_IO_CONNECT` handshake, disconnect pulses | `crashd.c`: `main`, `handle_msg` |
| `MsgSendPulse` at the receiver's priority, `MsgDeliverEvent` subscriptions | `sensord.c`: `udp_thread`; `crashd.c`: `notify_all` |
| `MsgSend` + `TimerTimeout` clients (can never hang) | `rcutil.h`: `rc_send_timed`; `qnx/recorder/recorder.c`; `qnx/rcctl/rcctl.c` |
| `timer_create` pulse timer: eCall countdown, SENSOR LOST watchdog, heartbeat | `crashd.c`: `main`, `tick`; `core/ecall.c` |
| `posix_spawn` with scheduling and signal-mask attributes, `sigtimedwait`, heartbeat supervision; demo flag `-c` forwarded to clusterd only; optional programs skipped if not installed | `qnx/supervisor/supervisor.c`: `spawn_kid`, `main` |
| Dashboard server: one `poll()` loop over non-blocking sockets, timed `MsgSend(GET_STATE)` to crashd, read-only ring, reads `/dev/rider` | `qnx/clusterd/clusterd.c`: `main`, `poll_crashd`, `build_json` |
| Low-priority CPU load on every core (`_syspage_ptr->num_cpu`) to prove priority isolation | `qnx/navmedia/navmedia.c` |
| IPC contract: names, priorities, pulse codes, message structs, heartbeat page | `qnx/common/ipc.h`, `qnx/common/health.h` |

## Build and run

**QNX version:** QNX SDP 8.0 (QNX Everywhere, free non-commercial licence)
**Target:** x86_64 QNX virtual machine (VMware Workstation)
**Toolchain:** `qcc -Vgcc_ntox86_64`

### Host tests (no QNX needed)

Requires MinGW gcc (or Linux gcc) and Python 3.

```
mingw32-make -f tests/Makefile.host test
```

Generates 240 randomised rides, checks the crypto against NIST / RFC 4231 vectors, stress-tests the lock-free ring, runs the detector and eCall logic, and cross-checks the black box with an independent Python implementation.

### QNX programs

Load the QNX SDP 8.0 environment (`qnxsdp-env.bat` / `source qnxsdp-env.sh`), then:

```
qnx\build_qnx.cmd                  # Windows
make -C qnx                        # Linux / macOS
```

Create the device key on the host with `python tools/keygen.py`, then copy it to the target as `/data/ridercore/device.key` (`chmod 600`), the programs from `qnx/*/build/` plus `qnx/run_all.sh` to `/data/ridercore/bin/`, and `web/index.html`, `web/app.js`, `web/style.css` to `/data/ridercore/web/`. On QNX, as root:

```
./run_all.sh start                 # supervisor starts sensord, crashd, recorder, clusterd, navmedia
./rcctl watch                      # live crash state
cat /dev/rider                     # sensor stats and jitter
```

`run_all.sh start` launches the supervisor, which starts all five services and enables demo mode (`-c`, the dashboard's fault-test buttons) on clusterd only. Open the dashboard at `http://<VM-IP>:8080`.

Feed it from the host with `python tools/scenario_gen.py send normal crash --host <VM-IP> --gap 0`, or run the Godot sim with the VM address in the `RIDERCORE_HOST` environment variable.

`web/style.css` is committed pre-built. Only to change the page's styling: `npm install`, then `npm run css`.

### Simulator keys

| Key | Action |
|---|---|
| W / S, A / D | Throttle / brake, steer |
| C, X | Crash (fall), frontal collision; riding into a warning sign also crashes |
| T, R | Motorcycle / e-trike, reset |
| B | **Blind mode**: the sim sends the ground-truth event label as 0 on the wire, so crashd visibly detects from raw acceleration, gyro, speed and lean alone |
| F2 | Record the ride to CSV. Recordings keep the true label even in blind mode: they are the answer key for evaluation |

## Detector results (host, randomised synthetic rides)

| Scenario | Runs | Alarms |
|---|---|---|
| normal / pothole / hard brake / parking drop / speed hump / rough road | 180 | **0** |
| crash: fall (half on rough roads) | 30 | **30**, all classified FALL |
| upright frontal collision (e-trike, no tip-over) | 30 | **30**, all classified COLLISION |

Confirmation delay (last impact → CONFIRMED): median 1.3 s, max 3.2 s, by design: the detector waits until the vehicle has stopped and stays still, which is what separates a crash from a pothole.

An upright collision is confirmed only when four signals agree: an IMU impact spike, a ≥ 2 g longitudinal deceleration, a stop from ≥ 22 km/h within 0.3 s, and post-impact stillness. Brakes can't stop that fast, a locked wheel produces no IMU spike, and a pothole spikes vertically. Less certain cases (BORDERLINE) give the rider 60 s instead of 30 s to press "I'M OK".

## Proof it runs on QNX 8.0

```
QNX vmware-qnx800-x86_64 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
```

**Sensor intake** (`cat /dev/rider` after a 12 s ride):

```
packets  1200 ok, 0 lost, 0 rejected (length 0, magic 0, version 0, non-finite 0, range 0)
jitter   inter-arrival ms: p50 10.1  p95 11.8  p99 14.6  max 84.1  (n=1199, 0 pauses >500 ms excluded)
sched    udp thread SCHED_FIFO priority 45
```

Inter-arrival covers the whole chain (host sender → VMware network → QNX), so outliers mostly reflect host scheduling. The detector times events from the sensor's own timestamps and the SENSOR LOST threshold is 200 ms. After `slay sensord` and a restart, `/dev/rider` reported `[reattached after restart]` with all pre-restart samples still readable.

**Crash detection and eCall** (`rcctl watch`):

| Test | Result |
|---|---|
| pothole | brief `IMPACT` → `CLEARED`, no countdown |
| crash (fall) | `COUNTDOWN 30 s`, kind fall, severity 2, peak 5.9 g, 36 km/h, lean 78° |
| no "I'M OK" | `DISPATCH … location`, then `DISPATCHED` |
| `rcctl cancel` | `CANCELLED`, back to `NORMAL` after 5 s |
| sensor stopped | `SENSOR LOST` within 200 ms; an active countdown keeps running |
| `slay sensord` | crashd keeps running and reports `SENSOR LOST` |

**Processing latency** (QNX receive timestamp → detector decision):

```
p50 20 us   p95 30 us   p99 100-180 us
```

The worst cases (1.7 ms alone, about 95 ms while the Godot sim also ran on the same laptop) are the VMware host briefly descheduling the VM.

**Supervision and black box:**

| Test | Result |
|---|---|
| crash shortly after a fresh start | `black box sealed: 895 records` (only 395 pre-impact samples existed yet + 500 after) |
| verified on the host by the independent Python verifier (same key fingerprint) | `[VALID] … OK - 895 records` |
| one value edited (speed at record 500) | `[TAMPERED] … record 500 tampered` |
| `slay crashd` | restarted, first heartbeat **210 ms** after it went down; recorder reconnected by itself |
| recorder frozen with `kill -STOP` | heartbeat stall detected, killed, restarted; healthy **105 ms** after the kill |

**Godot physics as an independent data source** (crashes produced by Godot's rigid-body engine, not by the generator the detector was tuned on):

| Ride | Result |
|---|---|
| potholes at speed | three `IMPACT → NORMAL`, no alarm |
| motorcycle crash (key C) | fall, severity 3, peak 24.9 g, 83 km/h, lean 115°, black box sealed: 1500 records |
| e-trike frontal collision (keys T, X) | upright collision, severity 3, peak 11.4 g, 90 km/h, lean 1°, black box sealed: 1500 records |

**Dashboard and fault tests** (all six processes live on QNX, driven by the Godot sim, watched in the browser):

| Test | Result |
|---|---|
| motorcycle into a warning sign | fall, severity 3, peak 25.7 g, 90 km/h, black box sealed: 1500 records |
| e-trike into a warning sign | upright collision, severity 3, peak 11.2 g, 59 km/h |
| "I'm OK" on the dashboard | `CANCELLED`, back to `NORMAL` after 5 s |
| no response for 30 s | "Emergency services called", with a card of the details sent to responders: kind, severity, speed, lean, location, black-box log ID |
| kill navigation/music | restarted by the supervisor |
| flood the sensor port (2 × 3,000 junk packets) | 6,000 rejected, **0 real packets lost** |
| kill the crash detector | restarted by the supervisor, dashboard live again |
| **overload every CPU core for 10 s** (priority 5) | decision latency p50 **20 µs**, p95 **40 µs**, p99 **150 → 260 µs** |

VM host preemption on Windows/VMware inflates the worst-case tail: about 95 ms whenever the Godot sim runs on the same laptop, the same before and during the CPU overload. On bare-metal QNX hardware this disappears.

## Black box

Each record is chained with HMAC-SHA256: `h_i = HMAC(K, h_{i-1} || sample_i)`. The final hash is sent to dispatch as an anchor. Three attacks are tested and all are caught:

| Attack | Result |
|---|---|
| Edit one value | `BAD_RECORD` at that record |
| Edit, then reseal with a guessed key | `BAD_GENESIS` |
| Edit, then reseal with the stolen real key | `ANCHOR_MISMATCH` (dispatch already holds the real head) |

The key comes from `tools/keygen.py` and is never committed; only its fingerprint is ever shown. The tests use a clearly labelled dummy key.

## Known limitations

- **A restarted crashd starts fresh.** A countdown in progress when crashd dies is lost (the supervisor restarts it in about 0.2 s). The black box is sealed independently by recorder: once recorder has accepted a crash, it finishes and writes the file in its own process even if crashd dies; only the anchor hand-off to the restarted crashd is skipped, and the file is kept. A production unit would keep the countdown in shared memory so a restarted crashd resumes it.
- **Timing comes from a VM.** Typical and p99 latency are QNX's own; the worst case reflects the Windows host descheduling the VM.
- **The dashboard has no login.** Anyone on the local network can view it, and in demo mode run the fault tests. Every POST needs an `X-RiderCore` header, so other websites open in the same browser can't trigger them.
- **Low-speed events are deliberately ignored.** A tip-over below riding speed (a parking drop) or an e-trike bump below 22 km/h raises no alarm, so a kerb tap doesn't call an ambulance.

## License

MIT, see [LICENSE](LICENSE).
