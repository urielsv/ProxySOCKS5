#include "sha256.h"

#include <string.h>

#include "secret.h"

/* Round constants from FIPS 180-4 section 4.2.2. */
static const uint32_t round_constants[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t rotate_right(uint32_t word, unsigned int bits) {
    return (word >> bits) | (word << (32 - bits));
}

static void compress(struct sha256 *ctx) {
    uint32_t words[64];

    for (size_t i = 0; i < 16; i++) {
        const uint8_t *p = ctx->block + 4 * i;
        words[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    }
    for (size_t i = 16; i < 64; i++) {
        uint32_t x = words[i - 15];
        uint32_t y = words[i - 2];
        uint32_t sigma0 = rotate_right(x, 7) ^ rotate_right(x, 18) ^ (x >> 3);
        uint32_t sigma1 = rotate_right(y, 17) ^ rotate_right(y, 19) ^ (y >> 10);
        words[i] = words[i - 16] + sigma0 + words[i - 7] + sigma1;
    }

    uint32_t work[8];
    memcpy(work, ctx->state, sizeof(work));
    for (size_t i = 0; i < 64; i++) {
        /* Working variables A through H follow the order in FIPS 180-4. */
        uint32_t a = work[0], b = work[1], c = work[2];
        uint32_t e = work[4], f = work[5], g = work[6];
        uint32_t sum1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        uint32_t choose = (e & f) ^ (~e & g);
        uint32_t first = work[7] + sum1 + choose + round_constants[i] + words[i];
        uint32_t sum0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);

        memmove(work + 1, work, 7 * sizeof(*work));
        work[4] += first;
        work[0] = first + sum0 + majority;
    }
    for (size_t i = 0; i < 8; i++) {
        ctx->state[i] += work[i];
    }
    secret_wipe(words, sizeof(words));
    secret_wipe(work, sizeof(work));
}

void sha256_init(struct sha256 *ctx) {
    *ctx = (struct sha256){
        .state = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c,
                  0x1f83d9ab, 0x5be0cd19},
    };
}

void sha256_update(struct sha256 *ctx, const void *data, size_t len) {
    const uint8_t *bytes = data;
    ctx->total_len += len;
    while (len > 0) {
        size_t available = SHA256_BLOCK_LEN - ctx->block_fill;
        size_t copy = len < available ? len : available;
        memcpy(ctx->block + ctx->block_fill, bytes, copy);
        ctx->block_fill += copy;
        bytes += copy;
        len -= copy;
        if (ctx->block_fill == SHA256_BLOCK_LEN) {
            compress(ctx);
            ctx->block_fill = 0;
        }
    }
}

void sha256_final(struct sha256 *ctx, uint8_t out[SHA256_DIGEST_LEN]) {
    uint64_t bit_len = ctx->total_len * 8;
    ctx->block[ctx->block_fill++] = 0x80;
    if (ctx->block_fill > SHA256_BLOCK_LEN - 8) {
        memset(ctx->block + ctx->block_fill, 0, SHA256_BLOCK_LEN - ctx->block_fill);
        compress(ctx);
        ctx->block_fill = 0;
    }
    memset(ctx->block + ctx->block_fill, 0, SHA256_BLOCK_LEN - 8 - ctx->block_fill);
    for (size_t i = 0; i < 8; i++) {
        ctx->block[SHA256_BLOCK_LEN - 1 - i] = (uint8_t)(bit_len >> (8 * i));
    }
    compress(ctx);
    for (size_t i = 0; i < SHA256_DIGEST_LEN; i++) {
        out[i] = (uint8_t)(ctx->state[i / 4] >> (24 - 8 * (i % 4)));
    }
    secret_wipe(ctx, sizeof(*ctx));
}

void sha256_digest(const void *data, size_t len, uint8_t out[SHA256_DIGEST_LEN]) {
    struct sha256 ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, data, len);
    sha256_final(&ctx, out);
}
