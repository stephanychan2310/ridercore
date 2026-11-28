/* hmac.h - HMAC-SHA256 (RFC 2104 / RFC 4231). */
#ifndef RC_HMAC_H
#define RC_HMAC_H

#include "sha256.h"

typedef struct {
    sha256_ctx_t inner;
    uint8_t      opad_key[SHA256_BLOCK_LEN];
} hmac_sha256_ctx_t;

void hmac_sha256_init(hmac_sha256_ctx_t *c, const uint8_t *key, size_t keylen);
void hmac_sha256_update(hmac_sha256_ctx_t *c, const void *data, size_t len);
void hmac_sha256_final(hmac_sha256_ctx_t *c, uint8_t out[SHA256_DIGEST_LEN]);
void hmac_sha256(const uint8_t *key, size_t keylen, const void *msg, size_t msglen, uint8_t out[SHA256_DIGEST_LEN]);

int  ct_equal(const uint8_t *a, const uint8_t *b, size_t n);  /* constant-time, 1 = equal */
void rc_secure_zero(void *p, size_t n);                        /* never optimised away */

#endif
