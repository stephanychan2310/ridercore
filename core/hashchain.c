#include "hashchain.h"
#include <string.h>
#include "hmac.h"

size_t rcl_file_size(uint32_t count)
{
    return sizeof(rcl_header_t) + (size_t)count * sizeof(rcl_record_t);
}

static void chain_step(const uint8_t *key, size_t keylen, const uint8_t prev[32], const rider_sample_t *s, uint8_t out[32])
{
    hmac_sha256_ctx_t c;
    hmac_sha256_init(&c, key, keylen);
    hmac_sha256_update(&c, prev, 32);
    hmac_sha256_update(&c, s, sizeof *s);
    hmac_sha256_final(&c, out);
}

rcl_status_t rcl_seal(const uint8_t *key, size_t keylen, const rider_sample_t *samples, uint32_t count,
    uint64_t impact_seq, uint64_t created_us, uint8_t *out, size_t outcap, uint8_t head_out[SHA256_DIGEST_LEN])
{
    if (!key || keylen == 0 || !out || (!samples && count > 0)) return RCL_ERR_ARGS;
    if (outcap < rcl_file_size(count)) return RCL_ERR_SPACE;

    rcl_header_t h;
    memset(&h, 0, sizeof h);
    h.magic = RCL_MAGIC;
    h.version = RCL_VERSION;
    h.rec_size = (uint16_t)sizeof(rcl_record_t);
    h.count = count;
    h.impact_seq = impact_seq;
    h.created_us = created_us;
    hmac_sha256(key, keylen, &h, offsetof(rcl_header_t, genesis), h.genesis);
    memcpy(out, &h, sizeof h);

    uint8_t prev[32];
    memcpy(prev, h.genesis, sizeof prev);
    uint8_t *p = out + sizeof h;
    for (uint32_t i = 0; i < count; i++, p += sizeof(rcl_record_t)) {
        rcl_record_t r;
        r.sample = samples[i];
        chain_step(key, keylen, prev, &samples[i], r.mac);
        memcpy(p, &r, sizeof r);
        memcpy(prev, r.mac, sizeof prev);
    }
    if (head_out) memcpy(head_out, prev, sizeof prev);
    return RCL_OK;
}

rcl_status_t rcl_verify(const uint8_t *key, size_t keylen, const uint8_t *buf, size_t len, const uint8_t *anchor, rcl_result_t *res)
{
    rcl_result_t local;
    if (!res) res = &local;
    memset(res, 0, sizeof *res);
    if (!key || keylen == 0 || !buf) return res->status = RCL_ERR_ARGS;
    if (len < sizeof(rcl_header_t)) return res->status = RCL_BAD_LENGTH;

    rcl_header_t h;
    memcpy(&h, buf, sizeof h);
    if (h.magic != RCL_MAGIC || h.version != RCL_VERSION || h.rec_size != sizeof(rcl_record_t)) return res->status = RCL_BAD_HEADER;
    res->count = h.count;
    res->impact_seq = h.impact_seq;
    if (len != rcl_file_size(h.count)) return res->status = RCL_BAD_LENGTH;

    uint8_t expect[32];
    hmac_sha256(key, keylen, buf, offsetof(rcl_header_t, genesis), expect);
    if (!ct_equal(expect, h.genesis, sizeof expect)) return res->status = RCL_BAD_GENESIS;

    const uint8_t *p = buf + sizeof h;
    for (uint32_t i = 0; i < h.count; i++, p += sizeof(rcl_record_t)) {
        rcl_record_t r;
        uint8_t prev[32];
        memcpy(&r, p, sizeof r);
        memcpy(prev, expect, sizeof prev);
        chain_step(key, keylen, prev, &r.sample, expect);
        if (!ct_equal(expect, r.mac, sizeof expect)) {
            res->bad_index = i;
            return res->status = RCL_BAD_RECORD;
        }
    }
    memcpy(res->head, expect, sizeof expect);
    if (anchor && !ct_equal(anchor, expect, sizeof expect)) return res->status = RCL_ANCHOR_MISMATCH;
    return res->status = RCL_OK;
}

const char *rcl_status_str(rcl_status_t s)
{
    switch (s) {
    case RCL_OK:              return "OK";
    case RCL_ERR_ARGS:        return "bad arguments";
    case RCL_ERR_SPACE:       return "output buffer too small";
    case RCL_BAD_HEADER:      return "bad header (not an RCL v1 file)";
    case RCL_BAD_LENGTH:      return "bad length (truncated or padded)";
    case RCL_BAD_GENESIS:     return "header tampered or wrong key";
    case RCL_BAD_RECORD:      return "record tampered";
    case RCL_ANCHOR_MISMATCH: return "chain does not match dispatch anchor";
    }
    return "unknown";
}
