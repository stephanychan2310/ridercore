/* hashchain.h - tamper-evident crash log (.rcl v1).
 *   header (64 B) + count x record (64 B sample + 32 B MAC)
 *   h_0 = HMAC(K, header[0..31]);  h_i = HMAC(K, h_{i-1} || sample_i);  head = h_count
 * The head is sent to dispatch as an anchor. tools/verify.py implements the same check. */
#ifndef RC_HASHCHAIN_H
#define RC_HASHCHAIN_H

#include <stddef.h>
#include <stdint.h>

#include "rider_proto.h"
#include "sha256.h"

#define RCL_MAGIC   0x314C4352u /* "RCL1" */
#define RCL_VERSION 1u

typedef struct RIDER_PACKED {
    uint32_t magic;
    uint16_t version;
    uint16_t rec_size;
    uint32_t count;
    uint32_t reserved;
    uint64_t impact_seq;
    uint64_t created_us;
    uint8_t  genesis[32];
} rcl_header_t;

typedef struct RIDER_PACKED {
    rider_sample_t sample;
    uint8_t        mac[32];
} rcl_record_t;

_Static_assert(sizeof(rcl_header_t) == 64, "rcl header");
_Static_assert(sizeof(rcl_record_t) == 96, "rcl record");
_Static_assert(offsetof(rcl_header_t, genesis) == 32, "genesis covers bytes 0..31");

typedef enum {
    RCL_OK = 0,
    RCL_ERR_ARGS,
    RCL_ERR_SPACE,
    RCL_BAD_HEADER,
    RCL_BAD_LENGTH,
    RCL_BAD_GENESIS,        /* header edited or wrong key */
    RCL_BAD_RECORD,         /* record edited (bad_index) */
    RCL_ANCHOR_MISMATCH     /* valid chain, but not the one dispatch holds */
} rcl_status_t;

typedef struct {
    rcl_status_t status;
    uint32_t     count;
    uint32_t     bad_index;
    uint64_t     impact_seq;
    uint8_t      head[SHA256_DIGEST_LEN];
} rcl_result_t;

size_t       rcl_file_size(uint32_t count);
rcl_status_t rcl_seal(const uint8_t *key, size_t keylen, const rider_sample_t *samples, uint32_t count, uint64_t impact_seq,
    uint64_t created_us, uint8_t *out, size_t outcap, uint8_t head_out[SHA256_DIGEST_LEN]);
rcl_status_t rcl_verify(const uint8_t *key, size_t keylen, const uint8_t *buf, size_t len, const uint8_t *anchor, rcl_result_t *res);   /* anchor may be NULL */
const char  *rcl_status_str(rcl_status_t s);

#endif
