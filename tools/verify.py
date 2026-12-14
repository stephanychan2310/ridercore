#!/usr/bin/env python3
"""verify.py - check, inspect and (for demos) tamper with RiderCore .rcl crash logs.

Independent Python implementation of core/hashchain.c using hashlib/hmac, so
agreement with the C code also cross-checks our hand-written SHA-256/HMAC.

  python tools/verify.py check crash.rcl --anchor-file crash.head
  python tools/verify.py dump  crash.rcl
  python tools/verify.py tamper crash.rcl edited.rcl --record 1000 --field speed_mps --value 8.3
  python tools/verify.py forge  crash.rcl forged.rcl --record 1000 --field speed_mps --value 8.3 \
                                --forge-key-text "attacker guess"

Key lookup for check/dump (first match wins): --test-key, --key-hex, --key-file,
env RIDER_HMAC_KEY (hex), keys/device.key (hex).
Exit code: 0 = valid, 1 = invalid (inverted with --expect-fail).
"""
import argparse
import hashlib
import hmac
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rider_wire import FIELD_OFFSETS, FIELDS, RIDER_FMT  # noqa: E402

RCL_MAGIC = 0x314C4352
RCL_VERSION = 1
HDR_FMT = "<IHHIIQQ32s"
HDR_SIZE = struct.calcsize(HDR_FMT)
REC_SIZE = 96
SAMPLE_SIZE = 64
assert HDR_SIZE == 64
# Clearly labelled dummy key shared with tests/test_core.c. NOT a secret.
TEST_KEY = b"RIDERCORE-TEST-KEY-NOT-SECRET-00"


def mac(key, *parts):
    return hmac.new(key, b"".join(parts), hashlib.sha256).digest()

def parse_header(buf):
    if len(buf) < HDR_SIZE:
        return None
    magic, ver, rec_size, count, _res, impact_seq, created_us, genesis = struct.unpack_from(HDR_FMT, buf)
    return dict(magic=magic, version=ver, rec_size=rec_size, count=count,
        impact_seq=impact_seq, created_us=created_us, genesis=genesis)

def verify(buf, key, anchor=None):
    """Return (status, detail, head). Mirrors rcl_verify() in core/hashchain.c."""
    h = parse_header(buf)
    if h is None:
        return "BAD_LENGTH", "file shorter than header", None
    if h["magic"] != RCL_MAGIC or h["version"] != RCL_VERSION or h["rec_size"] != REC_SIZE:
        return "BAD_HEADER", "not an RCL v1 file", None
    if len(buf) != HDR_SIZE + h["count"] * REC_SIZE:
        return "BAD_LENGTH", f"expected {HDR_SIZE + h['count'] * REC_SIZE} bytes, got {len(buf)}", None
    prev = mac(key, buf[:32])
    if not hmac.compare_digest(prev, h["genesis"]):
        return "BAD_GENESIS", "header tampered or wrong key", None
    for i in range(h["count"]):
        off = HDR_SIZE + i * REC_SIZE
        sample, stored = buf[off:off + SAMPLE_SIZE], buf[off + SAMPLE_SIZE:off + REC_SIZE]
        prev = mac(key, prev, sample)
        if not hmac.compare_digest(prev, stored):
            return "BAD_RECORD", f"record {i} tampered", None
    if anchor is not None and not hmac.compare_digest(prev, anchor):
        return "ANCHOR_MISMATCH", "chain is self-consistent but differs from the dispatch anchor", prev
    return "OK", f"{h['count']} records, impact_seq={h['impact_seq']}", prev


def reseal(buf, key):
    """Recompute every MAC with `key` (what an attacker would try after editing)."""
    out = bytearray(buf)
    prev = mac(key, bytes(out[:32]))
    out[32:64] = prev
    count = struct.unpack_from("<I", out, 8)[0]
    for i in range(count):
        off = HDR_SIZE + i * REC_SIZE
        prev = mac(key, prev, bytes(out[off:off + SAMPLE_SIZE]))
        out[off + SAMPLE_SIZE:off + REC_SIZE] = prev
    return bytes(out)


def edit_field(buf, record, field, value):
    out = bytearray(buf)
    count = struct.unpack_from("<I", out, 8)[0]
    if not 0 <= record < count:
        sys.exit(f"record {record} out of range (file has {count})")
    off = HDR_SIZE + record * REC_SIZE + FIELD_OFFSETS[field]
    old = struct.unpack_from("<f", out, off)[0]
    struct.pack_into("<f", out, off, value)
    print(f"record {record}: {field} {old:.3f} -> {value:.3f}")
    return bytes(out)


def load_key(a):
    if getattr(a, "test_key", False):
        return TEST_KEY
    if getattr(a, "key_hex", None):
        return bytes.fromhex(a.key_hex)
    if getattr(a, "key_file", None):
        with open(a.key_file) as f:
            return bytes.fromhex(f.read().strip())
    if os.environ.get("RIDER_HMAC_KEY"):
        return bytes.fromhex(os.environ["RIDER_HMAC_KEY"])
    default = os.path.join("keys", "device.key")
    if os.path.exists(default):
        with open(default) as f:
            return bytes.fromhex(f.read().strip())
    sys.exit("no key: use --test-key, --key-hex, --key-file, RIDER_HMAC_KEY or keys/device.key")


def read(path):
    with open(path, "rb") as f:
        return f.read()


def write(path, data):
    with open(path, "wb") as f:
        f.write(data)


def cmd_check(a):
    anchor = None
    if a.anchor:
        anchor = bytes.fromhex(a.anchor)
    elif a.anchor_file:
        with open(a.anchor_file) as f:
            anchor = bytes.fromhex(f.read().strip())
    status, detail, head = verify(read(a.file), load_key(a), anchor)
    ok = status == "OK"
    print(f"[{'VALID' if ok else 'TAMPERED'}] {a.file}: {status} - {detail}")
    if head:
        print(f"  head = {head.hex()}")
    if a.expect_fail:
        return 0 if not ok else 1
    return 0 if ok else 1


def cmd_dump(a):
    buf = read(a.file)
    h = parse_header(buf)
    if not h:
        sys.exit("not an RCL file")
    print(f"RCL v{h['version']}  records={h['count']}  impact_seq={h['impact_seq']}")
    if h["magic"] != RCL_MAGIC or h["version"] != RCL_VERSION or h["rec_size"] != REC_SIZE:
        print("chain: BAD_HEADER - not an RCL v1 file")
        return 1
    if len(buf) != HDR_SIZE + h["count"] * REC_SIZE:      # check before reading records
        print(f"chain: BAD_LENGTH - expected {HDR_SIZE + h['count'] * REC_SIZE} bytes, got {len(buf)}")
        return 1
    step = max(1, h["count"] // a.lines)
    for i in range(0, h["count"], step):
        off = HDR_SIZE + i * REC_SIZE
        d = dict(zip(FIELDS, struct.unpack_from(RIDER_FMT, buf, off)))
        amag = (d["ax"] ** 2 + d["ay"] ** 2 + d["az"] ** 2) ** 0.5
        print(f"  #{i:5d} t={d['sim_ts_us'] / 1e6:7.2f}s |a|={amag:6.2f}g "
            f"speed={d['speed_mps'] * 3.6:5.1f}km/h lean={d['lean_deg']:6.1f}")
    status, detail, _ = verify(buf, load_key(a))
    print(f"chain: {status} - {detail}")
    return 0


def cmd_tamper(a):
    buf = read(a.src)
    if a.field:
        out = edit_field(buf, a.record, a.field, a.value)
    else:
        b = bytearray(buf)
        off = a.offset if a.offset is not None else HDR_SIZE + (len(buf) - HDR_SIZE) // 2
        b[off] ^= 0x01
        print(f"flipped one bit at byte {off}")
        out = bytes(b)
    write(a.dst, out)
    return 0


def cmd_forge(a):
    # No --forge-key-text: simulate a stolen real key, taken from the usual key options.
    key = a.forge_key_text.encode() if a.forge_key_text else load_key(a)
    out = reseal(edit_field(read(a.src), a.record, a.field, a.value), key)
    write(a.dst, out)
    print(f"resealed whole chain with {'an attacker key' if a.forge_key_text else 'the REAL key (stolen)'}")
    return 0


def float32_value(text):
    """argparse type: a finite number that fits a float32 field (else a clean CLI error)."""
    try:
        v = float(text)
        struct.pack("<f", v)
    except (ValueError, OverflowError, struct.error):
        raise argparse.ArgumentTypeError(f"not a float32 value: {text!r}")
    if v != v or v in (float("inf"), float("-inf")):
        raise argparse.ArgumentTypeError(f"must be finite: {text!r}")
    return v


def add_key_args(p):
    p.add_argument("--test-key", action="store_true", help="use the public dummy test key")
    p.add_argument("--key-hex")
    p.add_argument("--key-file")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    c = sub.add_parser("check", help="verify a sealed log")
    c.add_argument("file")
    add_key_args(c)
    c.add_argument("--anchor", help="expected head hash (hex), as received by dispatch")
    c.add_argument("--anchor-file")
    c.add_argument("--expect-fail", action="store_true", help="exit 0 only if verification FAILS")
    c.set_defaults(fn=cmd_check)

    d = sub.add_parser("dump", help="print a summary of the records")
    d.add_argument("file")
    add_key_args(d)
    d.add_argument("--lines", type=int, default=20)
    d.set_defaults(fn=cmd_dump)

    t = sub.add_parser("tamper", help="edit a copy without resealing (naive attacker)")
    t.add_argument("src")
    t.add_argument("dst")
    t.add_argument("--record", type=int, default=0)
    t.add_argument("--field", choices=sorted(FIELD_OFFSETS))
    t.add_argument("--value", type=float32_value, default=0.0)
    t.add_argument("--offset", type=int, help="flip one bit at this byte instead")
    t.set_defaults(fn=cmd_tamper)

    f = sub.add_parser("forge", help="edit a copy AND reseal the chain (smart attacker)")
    f.add_argument("src")
    f.add_argument("dst")
    f.add_argument("--record", type=int, required=True)
    f.add_argument("--field", choices=sorted(FIELD_OFFSETS), required=True)
    f.add_argument("--value", type=float32_value, required=True)
    f.add_argument("--forge-key-text", help="attacker's key; omit to simulate a stolen real key")
    add_key_args(f)                                    # the "stolen" key, when --forge-key-text is omitted
    f.set_defaults(fn=cmd_forge)

    a = ap.parse_args()
    sys.exit(a.fn(a))


if __name__ == "__main__":
    main()
