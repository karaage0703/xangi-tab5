/* Compatibility interface for MicroLink's streaming BLAKE2s calls. */
#ifndef TAB5_BLAKE2S_H
#define TAB5_BLAKE2S_H
#include "compat_names.h"
#include "blake2.h"
#include "compat_undef.h"
#define BLAKE2S_BLOCK_SIZE 64
typedef struct { blake2s_state state; size_t outlen; } blake2s_ctx;
int blake2s_init(blake2s_ctx *ctx, size_t outlen, const void *key, size_t keylen);
void blake2s_update(blake2s_ctx *ctx, const void *data, size_t len);
void blake2s_final(blake2s_ctx *ctx, void *out);
int blake2s(void *out, size_t outlen, const void *key, size_t keylen, const void *data, size_t len);
#endif
