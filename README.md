# RiderCore

**A real-time safety computer for motorcycles and e-trikes, built on QNX 8.0.**

RiderCore detects a crash, calls for help if the rider doesn't respond, and seals a tamper-evident black-box record of the moments around it. Each job runs in its own QNX process, so one failing part can't take safety down with it.

**Want to try it?** [TRY_IT.md](TRY_IT.md) walks through reading the results, running the 13,000+ host tests in a few seconds, tampering with a black-box log, and running it on QNX 8.0.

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

Browser  <--SSH tunnel :8080-->   clusterd (prio 9 RR, below the shell: dashboard;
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
| Dashboard server: one `poll()` loop over non-blocking sockets, timed `MsgSend(GET_STATE)` to crashd, read-only ring, reads `/dev/rider`; loopback-only, `Host` and framing checks | `qnx/clusterd/clusterd.c`: `main`, `poll_crashd`, `build_json`; `qnx/clusterd/webcheck.c`: `rc_host_ok` |
| Low-priority CPU load on every core (`_syspage_ptr->num_cpu`) to prove priority isolation | `qnx/navmedia/navmedia.c` |
| IPC contract: names, priorities, pulse codes, message structs, heartbeat page | `qnx/common/ipc.h`, `qnx/common/health.h` |

## Build and run

- **QNX version:** QNX SDP 8.0 (QNX Everywhere, free non-commercial licence)
- **Target:** x86_64 virtual machine running the QNX 8.0 VMware target image (`vmware-qnx800-x86_64`, a QNX-supported target) on VMware Workstation
- **Toolchain:** `qcc -Vgcc_ntox86_64`

### Host tests (no QNX needed)

Requires MinGW gcc (or Linux gcc) and Python 3.

```
mingw32-make -f tests/Makefile.host test
```

Generates 240 randomised rides, checks the crypto against NIST / RFC 4231 vectors, stress-tests the lock-free ring, runs the detector and eCall logic, and cross-checks the black box with an independent Python implementation. `tests/test_web.c` runs the dashboard's `Host`, `X-RiderCore`, file-name and NaN/Inf checks against `qnx/clusterd/webcheck.c`, the same file clusterd links on QNX.

### QNX programs

Load the QNX SDP 8.0 environment (`qnxsdp-env.bat` / `source qnxsdp-env.sh`), then:

```
qnx\build_qnx.cmd                  # Windows
make -C qnx                        # Linux / macOS
```

Create the device key on the host with `python tools/keygen.py`, then copy it to the target as `/data/ridercore/device.key` (`chmod 600`), the programs from `qnx/*/build/` plus `qnx/run_all.sh` to `/data/ridercore/bin/`, and `web/index.html`, `web/app.js`, `web/style.css` to `/data/ridercore/web/`. On QNX, as root:

```
./run_all.sh demo                  # supervisor starts sensord, crashd, recorder, clusterd, navmedia
./rcctl watch                      # live crash state
cat /dev/rider                     # sensor stats and jitter
```

Both modes start the supervisor, which starts all five services. `./run_all.sh start` is normal mode; `./run_all.sh demo` also turns on the dashboard's fault-test buttons (`-c`, passed to clusterd only).

The dashboard only listens on the device itself (`127.0.0.1:8080`), in both modes. To view it from the host, open an SSH tunnel and browse `http://localhost:8080`:

```
ssh -N -L 8080:127.0.0.1:8080 qnxuser@<VM-IP>
```

Log in as `qnxuser`: a port forward needs no root. If the tunnel drops with `Corrupted MAC on input`, pin the crypto, trying these in order and keeping the first that stays up: `-c aes128-gcm@openssh.com` (AEAD, no separate MAC), then `-c aes128-ctr -o MACs=hmac-sha2-256-etm@openssh.com`, and only then `-c aes128-ctr -o MACs=hmac-sha2-256`.

`/data/ridercore` is root-only (`700`, files `600`), because it holds the device key and the crash logs. The shared memory (`/dev/shmem/rider_*`) is too: `run_all.sh` recreates it as `600` on every start. To export a crash log for `tools/verify.py`, copy it out as root first. Keep the device key outside any cloud-synced folder.

Feed it from the host with `python tools/scenario_gen.py send normal crash --host <VM-IP> --gap 0`, or run the Godot sim with the VM address in the `RIDERCORE_HOST` environment variable.

`web/style.css` is committed pre-built. Only to change the page's styling: `npm install`, then `npm run css`.

### Simulator keys

| Key | Action |
|---|---|
| W / S, A / D | Throttle / brake, steer |
| C, X | Crash (fall), frontal collision; riding into a warning sign also crashes |
| T | Motorcycle / e-trike |
| R, Home | Get back on the bike where you crashed (e.g. after "I'm OK"), restart at the beginning |
| B | **Blind mode**: the sim sends the ground-truth event label as 0 on the wire, so crashd visibly detects from raw acceleration, gyro, speed and lean alone |
| F2 | Record the ride to CSV. Recordings keep the true label even in blind mode: they are the answer key for evaluation |

## Detector results (host, randomised synthetic rides)

| Scenario | Runs | Alarms |
|---|---|---|
| normal / pothole / hard brake / parking drop / speed hump / rough road | 180 | **0** |
| crash: fall (half on rough roads) | 30 | **30**, all classified FALL |
| upright frontal collision (e-trike, no tip-over) | 30 | **30**, all classified COLLISION |

Confirmation delay (last impact → CONFIRMED): median 1.3 s, max 3.2 s, by design: the detector waits until the vehicle has stopped and stays still, which is what separates a crash from a pothole.

**Held-out check.** The thresholds were tuned on the 240 rides above (`make test`, seed 42). On 2,000 fresh rides from a seed never used for tuning, the detector caught **500 of 500** crashes (250 falls, 250 upright collisions) with **0** false alarms in 1,500 non-crash rides, confirmation delay median 1.3 s, max 4.5 s. Both sets come from the same generator, so this rules out tuning to one particular set of rides, not the gap to real sensors (chassis resonance, loose mounts, wheelies, kerbs), which only real-bike data can close. To reproduce (seed 20261202):

```
mingw32-make -f tests/Makefile.host heldout     # Linux: make -f ...
```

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
| **overload every CPU core for 10 s** (priority 5) | decision latency p50 **20 µs**, p95 **40 µs**, slowest 1% stays **under half a millisecond** (peak p99 **450 µs**) |

VM host preemption on Windows/VMware inflates the worst-case tail: about 95 ms whenever the Godot sim runs on the same laptop, the same before and during the CPU overload. On bare-metal QNX hardware this disappears.

## Black box

Each record is chained with HMAC-SHA256: `h_i = HMAC(K, h_{i-1} || sample_i)`. The final hash is the anchor that goes out with the emergency call. In this prototype dispatch is simulated, so the anchor stays on the device: crashd holds it, the dashboard shows it and the log records it. Three attacks are tested and all are caught:

| Attack | Result |
|---|---|
| Edit one value | `BAD_RECORD` at that record |
| Edit, then reseal with a guessed key | `BAD_GENESIS` |
| Edit, then reseal with the stolen real key | `ANCHOR_MISMATCH` (dispatch already holds the real head) |

The key comes from `tools/keygen.py` and is never committed; only its fingerprint is ever shown. The tests use a clearly labelled dummy key.

**What "tamper-evident" covers:** any change to a sealed log is detected: without the key by the HMAC chain, and even with the key by the anchor, once the anchor has left the device. It does not stop someone deleting a log, and it can't vouch for data that was already false before sealing (for example, from a compromised sensor). The 16-character "Crash log ID" on the dashboard is only the first 8 bytes of the anchor, a label for people; verification always uses the full 32-byte anchor.

## Known limitations

- **If crashd dies during the 30 s countdown, no emergency call goes out.** The supervisor restarts it in about 0.2 s, but the restarted crashd starts fresh, and a rider lying still produces no new impact to detect. The black box is sealed independently by recorder: once recorder has accepted a crash, it finishes and writes the file in its own process even if crashd dies; only the anchor hand-off to the restarted crashd is skipped, and the file is kept. The fix: crashd keeps the active countdown in its own shared memory (`0600`, opened only by crashd, unlike the heartbeat page), so a restarted crashd resumes it. It stores only a few fields (crash sequence, monotonic deadline, kind, severity, location) with a generation counter and checksum, never the raw `ecall_t`, so a restart can't reload corrupt state and crash again in a loop.
- **Timing comes from a VM.** Typical and p99 latency are QNX's own; the worst case reflects the Windows host descheduling the VM.
- **The dashboard has no login and speaks plain HTTP.** It only listens on the device and is reached through an SSH tunnel, which encrypts it on the way, so the network can't see it; without the tunnel (or with `-b` set to a network address) it would be unencrypted and open to anyone who can reach the VM. Browser attacks are blocked too: POSTs need an `X-RiderCore` header (other sites can't add it), the `Host` header must be `localhost` or an IP address (stops DNS rebinding), and `frame-ancestors 'none'` stops the page being framed to trick a click. The tunnel keeps out the network, not accounts on the VM: any local user, including the `qnxuser` account used for SSH, can reach `127.0.0.1:8080` and press "I'm OK". A product needs real authentication, or a display attached locally.
- **Security of the prototype, and what a product needs** (all processes run as root on one VM):
  - *Black box:* the HMAC key is symmetric, so anyone able to verify a log could also forge one, and the key sits on the same device as the logs. A product signs the final hash with a private key in a secure element (e.g. Ed25519), sends the anchor off-device with the call, and keeps off-device checkpoints so a deleted or truncated log is noticed.
  - *Sensor link:* UDP port 5005 accepts any well-formed packet: no authentication, no replay check, no plausibility check between samples or on GPS range, and a sustained flood keeps sensord's receive thread (priority 45) busy above recorder (40) and sensord's own lower-priority threads. Real sensors sit on a local bus; a networked one needs authenticated, rate-limited messages (e.g. AUTOSAR SecOC on CAN).
  - *Privileges:* local users are not kept apart. Any local process, not only root ones, can open crashd's channel and send `CANCEL` or `SEAL_DONE` (which is not write-once), take its 8 subscriber slots, or hand it an unchecked `sigevent`; `/dev/rider` is world-readable (`0444`); and clusterd itself sends the fault-test kills. A product runs each process as its own user with only the abilities it needs (`procmgr_ability()`), has crashd check senders with `ConnectClientInfo()` and events with `MsgVerifyEvent()`, and moves the fault-test kills into the supervisor so the dashboard can only ask.
  - *Real-time:* crashd's single thread takes on the priority of whoever sends it a message. While it answers clusterd (priority 9), any busy task at priority 10 or above can hold it off for as long as that task runs. A product creates crashd's channel with `_NTO_CHF_FIXED_PRIORITY`, or answers clients from a separate thread.
  - *Black box durability:* recorder `fsync()`s the log file but not its folder, so a power cut right after sealing could lose the new file's directory entry. Sealing also runs on recorder's only thread with no heartbeat, so storage that stalls for over 1 s would make the supervisor kill recorder mid-seal. If sealing or writing a crash fails, recorder logs an `ERROR` and does not retry that crash until it restarts (a restarted recorder resumes any unsealed crash). A product also syncs the folder, retries failed seals with a backoff, and seals on a separate thread.
  - *Process hygiene:* the supervisor's log pipe is not close-on-exec, so every child inherits it, and children inherit the supervisor's full environment. Use the key file, never `RIDER_HMAC_KEY`, when starting RiderCore, so the key can't reach clusterd.
  - *Cancelling:* "I'm OK" is a web button here; a product also needs a physical cancel switch.
- **Low-speed events are deliberately ignored.** A tip-over below riding speed (a parking drop) or an e-trike bump below 22 km/h raises no alarm, so a kerb tap doesn't call an ambulance.

## License

MIT, see [LICENSE](LICENSE).
