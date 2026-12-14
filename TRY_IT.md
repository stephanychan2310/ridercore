# Try RiderCore

Three ways in, from two minutes to a full run on QNX 8.0.

| | What you see | You need | Time |
|---|---|---|---|
| **1. Read** | The results tables in the [README](README.md) | A browser | 2 min |
| **2. Run the tests** | The detector, black box and crypto checked on your machine | gcc, make, Python 3 (no QNX) | 5 min |
| **3. Run it on QNX** | All six processes live on QNX 8.0, driven by the rider sim, watched in the dashboard | QNX SDP 8.0 (free licence), a VM, Godot 4 | 30-60 min |

## 2. Run the tests (no QNX needed)

The detector, eCall logic, lock-free ring and black box are pure C in `core/`, so they run on any desktop.

**Linux**

```
git clone https://github.com/stephanychan2310/ridercore.git
cd ridercore
make -f tests/Makefile.host test
```

**Windows** (MinGW gcc and Python 3 on `PATH`)

```
git clone https://github.com/stephanychan2310/ridercore.git
cd ridercore
mingw32-make -f tests/Makefile.host test
```

It finishes in a few seconds and ends with three lines to look for:

```
ALL TESTS PASSED: ... passed, 0 failed
WEB CHECKS PASSED: 47 cases (Host, X-RiderCore, file name, NaN/Inf).
CROSSCHECK PASSED: Python agrees with C, and all three tamper attacks were caught.
```

What it checks, in the order it prints:

| Section | What it shows |
|---|---|
| `[sha256]`, `[hmac]` | The crypto matches the NIST FIPS 180-4 and RFC 4231 test vectors |
| `[ring]` | The lock-free ring under 2,000,000 samples from a concurrent producer: 0 torn reads |
| `[ecall]` | Countdown, dispatch and "I'm OK" cancel |
| `[detector]` | 240 randomised rides (seed 42): **60 of 60** crashes caught, **0** alarms in 180 potholes, speed humps, rough roads, hard brakes and parking drops |
| `[pipeline]` | A crash flows sensor ring → detector → sealed black box |
| `CROSSCHECK` | An independent Python verifier accepts the sealed log, then catches an edited value (`BAD_RECORD`), a reseal with a guessed key (`BAD_GENESIS`) and a reseal with the stolen real key (`ANCHOR_MISMATCH`) |

**Held-out check.** The thresholds were tuned on the 240 rides above. To test them on 2,000 rides from a seed never used for tuning:

```
make -f tests/Makefile.host heldout          # Windows: mingw32-make -f ...
```

**Tamper with a log yourself.** After `test`, the sealed sample log is in `tests/out/`:

```
python3 tools/verify.py check  tests/out/sample.rcl --test-key --anchor-file tests/out/sample.head
python3 tools/verify.py tamper tests/out/sample.rcl tests/out/mine.rcl --record 500 --field speed_mps --value 1.0
python3 tools/verify.py check  tests/out/mine.rcl  --test-key --anchor-file tests/out/sample.head
```

On Windows, type `python` instead of `python3`.

The tests use a clearly labelled dummy key (`--test-key`). No real key is in the repository.

## 3. Run it on QNX 8.0

The full setup is in the README under [Build and run](README.md#build-and-run). In short:

1. **Get QNX.** Install QNX SDP 8.0 with a free non-commercial licence from QNX Everywhere, and boot the QNX 8.0 x86_64 VMware target image.
2. **Build.** Load the SDP environment, then run `qnx\build_qnx.cmd` (Windows) or `make -C qnx` (Linux/macOS).
3. **Install on the target.** Make a device key with `python tools/keygen.py`, then copy the key, the programs from `qnx/*/build/`, `qnx/run_all.sh` and the `web/` files to `/data/ridercore/` as the README describes.
4. **Start.** On the target, as root: `./run_all.sh demo`.
5. **Open the dashboard.** From the host: `ssh -N -L 8080:127.0.0.1:8080 qnxuser@<VM-IP>`, then browse `http://localhost:8080`.
6. **Ride.** Open `sim/` in Godot 4 with `RIDERCORE_HOST=<VM-IP>` set, or send scripted rides with `python tools/scenario_gen.py send normal crash --host <VM-IP> --gap 0`.

Things worth trying once it runs:

| Do this | Expect |
|---|---|
| Ride over potholes and speed humps | Brief `IMPACT`, then back to normal; no alarm |
| Press **C** in the sim (crash) | Crash detected, 30 s "Are you OK?" countdown |
| Press **I'm OK** on the dashboard | Call cancelled, back to normal after 5 s |
| Let the countdown run out | "Emergency services called", with the details sent to responders |
| **Overload the CPU for 10 s** (fault tests) | Decision latency stays in microseconds at p50 and p95 |
| **Kill the crash detector** (fault tests) | The supervisor restarts it in about 0.2 s; Restarts goes to 1 |
| **B** in the sim (blind mode) | The sim sends no crash labels; detection works from raw sensor data alone |

Known limits, including what changes on real hardware, are listed in the README under [Known limitations](README.md#known-limitations).
