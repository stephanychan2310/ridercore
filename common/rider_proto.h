/* rider_proto.h - RiderCore sensor packet: one UDP datagram = 64 bytes, little-endian.
 * Mirrored in tools/rider_wire.py and sim/rider.gd. `flags` is ground truth for
 * evaluation only; the detector never reads it. */
#ifndef RIDER_PROTO_H
#define RIDER_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define RIDER_MAGIC     0x45444952u /* "RIDE" */
#define RIDER_PROTO_VER 1u
#define RIDER_UDP_PORT  5005u
#define RIDER_RATE_HZ   100u

#define RIDER_TAG_NORMAL       0u
#define RIDER_TAG_POTHOLE      1u
#define RIDER_TAG_HARD_BRAKE   2u
#define RIDER_TAG_PARKING_DROP 3u
#define RIDER_TAG_CRASH        4u
#define RIDER_TAG_SPEED_HUMP   5u
#define RIDER_TAG_ROUGH_ROAD   6u
#define RIDER_TAG_FRONTAL      7u

#if defined(__GNUC__)
#define RIDER_PACKED __attribute__((packed))
#else
#error "RiderCore needs gcc, qcc or clang"
#endif

typedef struct RIDER_PACKED {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;
    uint32_t seq;
    uint32_t reserved;
    uint64_t sim_ts_us;
    float    ax, ay, az;     /* g, bike frame: X forward, Y left, Z up (1 g at rest) */
    float    gx, gy, gz;     /* deg/s */
    float    speed_mps;
    float    lean_deg;       /* 0 upright, 90 lying on its side */
    int32_t  lat_e7, lon_e7; /* degrees * 1e7 */
} rider_sample_t;

_Static_assert(sizeof(rider_sample_t) == 64, "wire size");
_Static_assert(offsetof(rider_sample_t, sim_ts_us) == 16, "wire offset");
_Static_assert(offsetof(rider_sample_t, ax) == 24, "wire offset");
_Static_assert(offsetof(rider_sample_t, speed_mps) == 48, "wire offset");
_Static_assert(offsetof(rider_sample_t, lat_e7) == 56, "wire offset");
_Static_assert(sizeof(float) == 4, "IEEE-754 floats");

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__)
#error "wire format is little-endian"
#endif

#endif
