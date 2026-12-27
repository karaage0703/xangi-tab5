#include "blake2s.h"
int blake2s_init(blake2s_ctx *ctx, size_t outlen, const void *key, size_t keylen) {
    if (!ctx || (!key && keylen)) return -1;
    ctx->outlen = outlen;
    return keylen ? ref_blake2s_init_key(&ctx->state, outlen, key, keylen)
                  : ref_blake2s_init(&ctx->state, outlen);
}
void blake2s_update(blake2s_ctx *ctx, const void *data, size_t len) {
    (void)ref_blake2s_update(&ctx->state, data, len);
}
void blake2s_final(blake2s_ctx *ctx, void *out) {
    (void)ref_blake2s_final(&ctx->state, out, ctx->outlen);
}
int blake2s(void *out, size_t outlen, const void *key, size_t keylen, const void *data, size_t len) {
    return ref_blake2s(out, outlen, data, len, key, keylen);
}
