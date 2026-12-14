"""rider_wire.py - Python mirror of common/rider_proto.h (keep in sync!)."""
import math
import struct

RIDER_FMT = "<IHHIIQffffffffii"     # little-endian, 64 bytes
RIDER_SIZE = struct.calcsize(RIDER_FMT)
assert RIDER_SIZE == 64, RIDER_SIZE

RIDER_MAGIC = 0x45444952            # b"RIDE"
RIDER_PROTO_VER = 1
RIDER_UDP_PORT = 5005
RIDER_RATE_HZ = 100

TAGS = {"normal": 0, "pothole": 1, "hard_brake": 2, "parking_drop": 3, "crash": 4,
    "speed_hump": 5, "rough_road": 6, "frontal_collision": 7}
TAG_NAMES = {v: k for k, v in TAGS.items()}

FIELDS = ("magic", "version", "flags", "seq", "reserved", "sim_ts_us",
    "ax", "ay", "az", "gx", "gy", "gz", "speed_mps", "lean_deg", "lat_e7", "lon_e7")
FLOAT_FIELDS = ("ax", "ay", "az", "gx", "gy", "gz", "speed_mps", "lean_deg")
# Byte offset of each float field inside the 64-byte sample (used by verify.py tamper).
FIELD_OFFSETS = {"ax": 24, "ay": 28, "az": 32, "gx": 36, "gy": 40, "gz": 44,
    "speed_mps": 48, "lean_deg": 52}


def pack(row: dict) -> bytes:
    # CSV rows call the timestamp ts_us; unpack() returns sim_ts_us. Accept both, so pack(unpack(x)) works.
    ts_us = row["ts_us"] if "ts_us" in row else row["sim_ts_us"]
    return struct.pack(
        RIDER_FMT, RIDER_MAGIC, RIDER_PROTO_VER, int(row.get("flags", 0)) & 0xFFFF,
        int(row["seq"]) & 0xFFFFFFFF, 0, int(ts_us),
        float(row["ax"]), float(row["ay"]), float(row["az"]),
        float(row["gx"]), float(row["gy"]), float(row["gz"]),
        float(row["speed_mps"]), float(row["lean_deg"]),
        int(row["lat_e7"]), int(row["lon_e7"]))


def unpack(data: bytes) -> dict:
    """Decode and validate one datagram. Raises ValueError on anything malformed."""
    if len(data) != RIDER_SIZE:
        raise ValueError(f"bad length {len(data)}")
    d = dict(zip(FIELDS, struct.unpack(RIDER_FMT, data)))
    if d["magic"] != RIDER_MAGIC:
        raise ValueError(f"bad magic 0x{d['magic']:08x}")
    if d["version"] != RIDER_PROTO_VER:
        raise ValueError(f"bad version {d['version']}")
    for f in FLOAT_FIELDS:
        if not math.isfinite(d[f]):
            raise ValueError(f"non-finite {f}")
    return d
