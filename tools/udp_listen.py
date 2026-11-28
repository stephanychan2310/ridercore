#!/usr/bin/env python3
"""udp_listen.py - receive and decode RiderCore sensor packets on the host.

Use it to prove the sender (scenario_gen.py or the Godot sim) works before QNX
is involved:
  python tools/udp_listen.py                 # listen on 0.0.0.0:5005
  python tools/udp_listen.py --every 10      # print every 10th packet
"""
import argparse
import os
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rider_wire import RIDER_UDP_PORT, TAG_NAMES, unpack  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=RIDER_UDP_PORT)
    ap.add_argument("--every", type=int, default=25, help="print every Nth packet (default 25 = 4/s)")
    a = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((a.bind, a.port))
    sock.settimeout(0.5)
    print(f"listening on {a.bind}:{a.port}  (Ctrl+C to stop)")

    rx = bad = lost = 0
    last_seq = None
    win_rx, win_t = 0, time.monotonic()
    try:
        while True:
            try:
                data, src = sock.recvfrom(2048)
            except socket.timeout:
                data = None
            now = time.monotonic()
            if data is not None:
                try:
                    d = unpack(data)
                except ValueError as e:
                    bad += 1
                    print(f"  rejected packet: {e}")  # no IPs on screen (privacy)
                    continue
                rx += 1
                win_rx += 1
                if last_seq is not None and d["seq"] > last_seq + 1:
                    lost += d["seq"] - last_seq - 1
                last_seq = d["seq"]
                if a.every <= 1 or rx % a.every == 1:
                    amag = (d["ax"] ** 2 + d["ay"] ** 2 + d["az"] ** 2) ** 0.5
                    print(f"seq={d['seq']:6d} t={d['sim_ts_us'] / 1e6:7.2f}s |a|={amag:5.2f}g "
                        f"speed={d['speed_mps'] * 3.6:5.1f}km/h lean={d['lean_deg']:6.1f} "
                        f"tag={TAG_NAMES.get(d['flags'], d['flags'])}")
            if now - win_t >= 5.0:
                print(f"  [{win_rx / (now - win_t):5.1f} pkt/s | total {rx} ok, {lost} lost, {bad} rejected]")
                win_rx, win_t = 0, now
    except KeyboardInterrupt:
        pass
    print(f"done: {rx} ok, {lost} lost (seq gaps), {bad} rejected")


if __name__ == "__main__":
    main()
