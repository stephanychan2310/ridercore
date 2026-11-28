#include "hmac.h"
#include <string.h>

void rc_secure_zero(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) *v++ = 0;
}

void hmac_sha256_init(hmac_sha256_ctx_t *c, const uint8_t *key, size_t keylen)
{
    uint8_t k0[SHA256_BLOCK_LEN] = {0};
    uint8_t ipad[SHA256_BLOCK_LEN];
    if (keylen > SHA256_BLOCK_LEN) sha256(key, keylen, k0);
    else if (keylen > 0) memcpy(k0, key, keylen);
    for (unsigned i = 0; i < SHA256_BLOCK_LEN; i++) {
        ipad[i]        = (uint8_t)(k0[i] ^ 0x36u);
        c->opad_key[i] = (uint8_t)(k0[i] ^ 0x5cu);
    }
    sha256_init(&c->inner);
    sha256_update(&c->inner, ipad, sizeof ipad);
    rc_secure_zero(k0, sizeof k0);
    rc_secure_zero(ipad, sizeof ipad);
}

void hmac_sha256_update(hmac_sha256_ctx_t *c, const void *data, size_t len)
{
    sha256_update(&c->inner, data, len);
}

void hmac_sha256_final(hmac_sha256_ctx_t *c, uint8_t out[SHA256_DIGEST_LEN])
{
    uint8_t ih[SHA256_DIGEST_LEN];
    sha256_ctx_t outer;
    sha256_final(&c->inner, ih);
    sha256_init(&outer);
    sha256_update(&outer, c->opad_key, sizeof c->opad_key);
    sha256_update(&outer, ih, sizeof ih);
    sha256_final(&outer, out);
    rc_secure_zero(ih, sizeof ih);
    rc_secure_zero(c, sizeof *c);
}

void hmac_sha256(const uint8_t *key, size_t keylen, const void *msg, size_t msglen, uint8_t out[SHA256_DIGEST_LEN])
{
    hmac_sha256_ctx_t c;
    hmac_sha256_init(&c, key, keylen);
    hmac_sha256_update(&c, msg, msglen);
    hmac_sha256_final(&c, out);
}

int ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) diff = (uint8_t)(diff | (a[i] ^ b[i]));
    return diff == 0;
}
