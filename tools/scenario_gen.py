#!/usr/bin/env python3
"""scenario_gen.py - synthetic 100 Hz rider sensor data for RiderCore.

  batch -> test rides for the C detector (tests/data/*.csv + manifest.txt)
  send  -> stream rides over UDP to sensord or udp_listen.py

Scenarios: normal, pothole, hard_brake, parking_drop, crash, speed_hump, rough_road,
frontal_collision (upright e-trike hit). --randomize adds per-run sensor bias, noise,
packet drops and varied magnitudes; half the randomised crashes happen on rough roads.

Examples:
  python tools/scenario_gen.py batch --out tests/data --per-scenario 20 --seed 42 --randomize
  python tools/scenario_gen.py csv crash -o crash.csv --seed 1
  python tools/scenario_gen.py send rough_road speed_hump crash --host localhost
  python tools/scenario_gen.py send crash --host <VM-IP> --loop --blind
"""
import argparse
import csv
import math
import os
import random
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rider_wire import RIDER_RATE_HZ, RIDER_UDP_PORT, TAGS, pack  # noqa: E402

DT = 1.0 / RIDER_RATE_HZ
G = 9.81
START_LAT, START_LON = 14.5826, 120.9787   # public landmark (Rizal Park, Manila)
COLUMNS = ["seq", "ts_us", "flags", "ax", "ay", "az", "gx", "gy", "gz", "speed_mps", "lean_deg", "lat_e7", "lon_e7"]
FLOAT_COLS = ("ax", "ay", "az", "gx", "gy", "gz", "speed_mps", "lean_deg")
SCENARIOS = list(TAGS.keys())
WHEELBASE_M = 1.3


def half_sine(t, start, width):
    """0..1..0 bump over [start, start+width], else 0."""
    if start <= t <= start + width:
        return math.sin(math.pi * (t - start) / width)
    return 0.0


def make_bumps(rng, t_start, t_end, a_lo=1.5, a_hi=5.5):
    """Random potholes/bumps for a rough road: list of (time, width, amplitude)."""
    bumps, t = [], t_start + rng.uniform(0.2, 1.0)
    while t < t_end:
        bumps.append((t, rng.uniform(0.03, 0.07), rng.uniform(a_lo, a_hi)))
        t += rng.uniform(0.5, 3.0)
    return bumps


def gen_run(scenario, rng, randomize=False, duration=12.0):
    """Return a list of row dicts (one per received sample) for one run.

    Bike frame: X forward, Y left, Z up. Accel in g (includes gravity),
    gyro in deg/s, lean in degrees (0 upright, ~90 lying on its side).
    """
    if scenario not in TAGS:
        raise ValueError(f"unknown scenario {scenario!r}; choose from {SCENARIOS}")
    tag = TAGS[scenario]

    if randomize:
        abias = [rng.uniform(-0.15, 0.15) for _ in range(3)]
        anoise = rng.uniform(0.01, 0.06)
        gbias = [rng.uniform(-2.0, 2.0) for _ in range(3)]
        gnoise = rng.uniform(0.5, 3.0)
        drop_p = rng.uniform(0.01, 0.05)
    else:
        abias, anoise, gbias, gnoise, drop_p = [0.0] * 3, 0.01, [0.0] * 3, 0.5, 0.0

    t0 = rng.uniform(3.0, 4.0)                          # event time
    v = rng.uniform(8.0, 20.0)
    lean_amp = rng.uniform(5.0, 20.0)                   # gentle weaving while riding
    lean_per = rng.uniform(4.0, 8.0)
    lean_phase = rng.uniform(0, 2 * math.pi)
    stopped_lean = rng.uniform(2.0, 5.0)
    rough_sigma = 0.0                                   # extra road vibration (g)
    bumps = []

    p = {}
    if scenario == "parking_drop":
        v = 0.0
        p.update(T=rng.uniform(0.6, 1.0), lf=rng.uniform(85.0, 95.0), A=rng.uniform(2.5, 5.0))
    elif scenario == "pothole":
        p.update(w=rng.uniform(0.04, 0.07), A=rng.uniform(2.5, 5.5), dv=rng.uniform(0.2, 0.6))
    elif scenario == "hard_brake":
        p.update(decel=rng.uniform(0.7, 1.0))
    elif scenario == "speed_hump":
        v = rng.uniform(7.0, 12.0)
        lean_amp = rng.uniform(0.0, 4.0)                # straight road
        vh = rng.uniform(1.5, 5.0)                      # speed over the hump (some below 3 m/s)
        p.update(v0=v, vh=vh, brake_t=t0 - (v - vh) / (0.3 * G) - 0.3,
            w=rng.uniform(0.08, 0.14), Af=rng.uniform(1.5, 4.0), Ar=rng.uniform(1.0, 3.5),
            rear_dt=WHEELBASE_M / vh)
    elif scenario == "rough_road":
        v = rng.uniform(5.0, 15.0)
        rough_sigma = rng.uniform(0.15, 0.4)
        bumps = make_bumps(rng, 0.0, duration)
    elif scenario == "frontal_collision":                # e-trike hits something, stays upright
        v = rng.uniform(6.5, 15.0)                      # 23..54 km/h
        lean_amp = rng.uniform(0.0, 3.0)
        p.update(w=rng.uniform(0.06, 0.12), A=rng.uniform(4.0, 10.0), stop_T=rng.uniform(0.08, 0.25), v_hit=None)
    elif scenario == "crash":
        d = [rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-0.5, 1)]
        n = math.sqrt(sum(x * x for x in d)) or 1.0
        p.update(w=rng.uniform(0.06, 0.15), A=rng.uniform(5.0, 14.0), dir=[x / n for x in d],
            gspike=[rng.uniform(-500, 500) for _ in range(3)],
            T=rng.uniform(0.5, 1.2), lf=rng.uniform(70.0, 100.0) * rng.choice((-1, 1)),
            mu=rng.uniform(0.5, 0.9))
        if randomize and rng.random() < 0.5:            # crash on a bumpy road
            v = rng.uniform(6.0, 15.0)
            rough_sigma = rng.uniform(0.15, 0.4)
            bumps = make_bumps(rng, 0.0, t0 - 0.05)

    lat, lon = START_LAT, START_LON
    lean_at_event = None
    pothole_applied = False
    tumble = [0.0] * 6
    rows = []

    for i in range(int(duration * RIDER_RATE_HZ)):
        t = i * DT
        ax = gx = gy = gz = 0.0
        extra = [0.0, 0.0, 0.0]                         # event accelerations on top of gravity
        ph = 2 * math.pi * t / lean_per + lean_phase
        base_lean = lean_amp * math.sin(ph)
        base_gx = lean_amp * 2 * math.pi / lean_per * math.cos(ph)
        lean, gx = base_lean, base_gx
        riding = True                                   # coordinated-turn vs static-gravity model

        # Rough-road potholes (rough_road, and before the crash on bumpy crash runs).
        for (bt, bw, ba) in bumps:
            b = half_sine(t, bt, bw)
            r = half_sine(t, bt + bw, bw)
            if b or r:
                extra[2] += ba * b - 0.4 * ba * r
                gy += 60.0 * b - 30.0 * r

        if scenario == "pothole":
            b = half_sine(t, t0, p["w"])
            r = half_sine(t, t0 + p["w"], p["w"])
            extra[2] += p["A"] * b - 0.4 * p["A"] * r
            gy += 80.0 * b - 40.0 * r
            if t >= t0 and not pothole_applied:
                v = max(0.0, v - p["dv"])
                pothole_applied = True

        elif scenario == "speed_hump":
            if p["brake_t"] <= t < t0 and v > p["vh"]:          # slow down for the hump
                v = max(p["vh"], v - 0.3 * G * DT)
                ax = -0.3
            for (ts, amp) in ((t0, p["Af"]), (t0 + p["rear_dt"], p["Ar"])):  # front, rear wheel
                b = half_sine(t, ts, p["w"])
                r = half_sine(t, ts + p["w"], p["w"])
                extra[2] += amp * b - 0.3 * amp * r
                gy += 30.0 * b - 15.0 * r
            if t > t0 + p["rear_dt"] + 0.3 and v < p["v0"]:      # speed back up
                v = min(p["v0"], v + 0.2 * G * DT)
                ax = 0.2

        elif scenario == "hard_brake":
            if t >= t0:
                a = p["decel"] * min(1.0, (t - t0) / 0.15)
                if v > 0:
                    v = max(0.0, v - a * G * DT)
                    ax = -a
                    gy = -15.0 * a
                if lean_at_event is None:
                    lean_at_event = base_lean
                k = math.exp(-(t - t0) / 0.5)
                lean = stopped_lean + (lean_at_event - stopped_lean) * k
                gx = -(lean_at_event - stopped_lean) * k / 0.5
            riding = v > 1.0

        elif scenario == "parking_drop":
            riding = False
            gx = 0.0
            T, lf = p["T"], p["lf"]
            if t < t0:
                lean = stopped_lean
            elif t < t0 + T:
                f = (t - t0) / T
                lean = stopped_lean + (lf - stopped_lean) * f * f
                gx = (lf - stopped_lean) * 2 * f / T
            else:
                lean = lf
                b = half_sine(t, t0 + T, 0.03)
                extra[1] += p["A"] * b
                extra[2] += 0.5 * p["A"] * b

        elif scenario == "crash" and t >= t0:
            riding = False
            if lean_at_event is None:
                lean_at_event = base_lean
            te = t - t0
            b = half_sine(t, t0, p["w"])
            for j in range(3):
                extra[j] += p["A"] * b * p["dir"][j]
            gx = p["gspike"][0] * b
            gy += p["gspike"][1] * b
            gz += p["gspike"][2] * b
            f = min(1.0, te / 0.4)
            lean = lean_at_event + (p["lf"] - lean_at_event) * f
            if p["w"] < te < p["w"] + p["T"]:               # tumble: chaotic motion
                if i % 5 == 0:
                    tumble = [rng.uniform(-3, 3) for _ in range(3)] + [rng.uniform(-400, 400) for _ in range(3)]
                for j in range(3):
                    extra[j] += tumble[j]
                gx += tumble[3]
                gy += tumble[4]
                gz += tumble[5]
            if v > 0:                                       # sliding to a stop
                v = max(0.0, v - p["mu"] * G * DT)
                ax -= p["mu"]

        elif scenario == "frontal_collision" and t >= t0:
            riding = False
            if lean_at_event is None:
                lean_at_event = base_lean
                p["v_hit"] = v
            te = t - t0
            b = half_sine(t, t0, p["w"])
            extra[0] -= p["A"] * b                          # longitudinal deceleration spike (X)
            extra[2] += 0.3 * p["A"] * b                    # some vertical jolt
            gy += -120.0 * b                                # nose pitches forward
            lean = lean_at_event * max(0.0, 1.0 - te / 0.3) # settles upright, never tips
            gx = 0.0
            v = max(0.0, p["v_hit"] * (1.0 - te / p["stop_T"]))  # stops in 0.08..0.25 s

        lr = math.radians(lean)
        if riding and v > 1.0:
            az = 1.0 / max(0.3, math.cos(lr))   # coordinated turn: load along the bike's up axis
            ay_g = 0.0
            gz += math.degrees(G * math.tan(lr) / v)
        else:
            az = math.cos(lr)                    # static: gravity tilts into the bike frame
            ay_g = math.sin(lr)
        moving = v > 0.5
        vib = (0.02 + 0.004 * v) if moving else 0.0
        rough = rough_sigma if (moving and riding) else 0.0

        a_true = [ax + extra[0], ay_g + extra[1], az + extra[2]]
        a_out = [a_true[j] + abias[j] + rng.gauss(0, anoise) + (rng.gauss(0, vib) if vib else 0.0)
            + (rng.gauss(0, rough * (1.0 if j == 2 else 0.4)) if rough else 0.0) for j in range(3)]
        g_out = [gx + gbias[0] + rng.gauss(0, gnoise),
            gy + gbias[1] + rng.gauss(0, gnoise),
            gz + gbias[2] + rng.gauss(0, gnoise)]
        speed = max(0.0, v + rng.gauss(0, 0.05)) if v > 0 else 0.0
        lean_meas = lean + rng.gauss(0, 0.5)
        lon += v * DT / (111320.0 * math.cos(math.radians(lat)))

        if drop_p and rng.random() < drop_p:
            continue                                     # packet lost: leaves a seq gap
        rows.append({
            "seq": i, "ts_us": int(round(t * 1e6)), "flags": tag,
            "ax": a_out[0], "ay": a_out[1], "az": a_out[2],
            "gx": g_out[0], "gy": g_out[1], "gz": g_out[2],
            "speed_mps": speed, "lean_deg": lean_meas,
            "lat_e7": int(round(lat * 1e7)), "lon_e7": int(round(lon * 1e7)),
        })
    return rows


def write_csv(path, rows):
    with open(path, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=COLUMNS)
        w.writeheader()
        for r in rows:
            w.writerow({k: (f"{r[k]:.6f}" if k in FLOAT_COLS else r[k]) for k in COLUMNS})


def read_csv(path):
    with open(path, newline="") as f:
        return [{k: (float(v) if k in FLOAT_COLS else int(v)) for k, v in r.items()} for r in csv.DictReader(f)]


def cmd_batch(a):
    os.makedirs(a.out, exist_ok=True)
    rng = random.Random(a.seed)
    lines = []
    for sc in SCENARIOS:
        for k in range(a.per_scenario):
            name = f"{sc}_{k:03d}.csv"
            write_csv(os.path.join(a.out, name), gen_run(sc, random.Random(rng.random()), a.randomize))
            lines.append(f"{name} {sc}")
    with open(os.path.join(a.out, "manifest.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print(f"wrote {len(lines)} runs to {a.out} (randomize={a.randomize}, seed={a.seed})")


def cmd_csv(a):
    rows = gen_run(a.scenario, random.Random(a.seed), a.randomize)
    write_csv(a.output, rows)
    print(f"wrote {len(rows)} samples to {a.output}")


def cmd_send(a):
    rng = random.Random(a.seed)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    dest = (a.host, a.port)
    seq_off = ts_off = sent = 0
    print(f"sending to {dest[0]}:{dest[1]} at {RIDER_RATE_HZ} Hz  (Ctrl+C to stop)")
    try:
        while True:
            for item in a.items:
                rows = read_csv(item) if item.endswith(".csv") else gen_run(item, rng, a.randomize)
                print(f"  -> {item}: {len(rows)} samples")
                if not rows:
                    continue                                # empty CSV: nothing to send
                start = time.perf_counter()
                first_ts = rows[0]["ts_us"]
                for r in rows:
                    delay = start + (r["ts_us"] - first_ts) / 1e6 / a.speed - time.perf_counter()
                    if delay > 0:
                        time.sleep(delay)
                    out = dict(r)
                    out["seq"] = r["seq"] + seq_off
                    out["ts_us"] = r["ts_us"] - first_ts + ts_off
                    if a.blind:
                        out["flags"] = 0
                    sock.sendto(pack(out), dest)
                    sent += 1
                seq_off += rows[-1]["seq"] + 1
                ts_off += rows[-1]["ts_us"] - first_ts + int(1e6 * DT)
                if a.gap > 0:
                    time.sleep(a.gap)
                    ts_off += int(a.gap * 1e6)
            if not a.loop:
                break
    except KeyboardInterrupt:
        pass
    print(f"sent {sent} packets")


def positive_float(text):
    v = float(text)
    if not v > 0 or math.isinf(v):     # also rejects NaN
        raise argparse.ArgumentTypeError(f"must be a number above 0, got {text}")
    return v


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    b = sub.add_parser("batch", help="write many runs + manifest.txt")
    b.add_argument("--out", default="tests/data")
    b.add_argument("--per-scenario", type=int, default=20)
    b.add_argument("--seed", type=int, default=42)
    b.add_argument("--randomize", action="store_true")
    b.set_defaults(fn=cmd_batch)

    c = sub.add_parser("csv", help="write one run to CSV")
    c.add_argument("scenario", choices=SCENARIOS)
    c.add_argument("-o", "--output", required=True)
    c.add_argument("--seed", type=int, default=1)
    c.add_argument("--randomize", action="store_true")
    c.set_defaults(fn=cmd_csv)

    s = sub.add_parser("send", help="stream runs over UDP in real time")
    s.add_argument("items", nargs="+", help="scenario names and/or CSV files, played in order")
    s.add_argument("--host", default="localhost")
    s.add_argument("--port", type=int, default=RIDER_UDP_PORT)
    s.add_argument("--seed", type=int, default=7)
    s.add_argument("--randomize", action="store_true")
    s.add_argument("--loop", action="store_true")
    s.add_argument("--blind", action="store_true", help="zero the ground-truth flags field")
    s.add_argument("--speed", type=positive_float, default=1.0, help="playback speed multiplier (> 0)")
    s.add_argument("--gap", type=float, default=1.0, help="seconds of silence between runs")
    s.set_defaults(fn=cmd_send)

    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
