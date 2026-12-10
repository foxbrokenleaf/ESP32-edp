/*
 * @FilePath: \epd\main\sm3.c
 * @Description: 国密 SM3 杂凑算法实现（GB/T 32905-2016）。
 *
 * 算法结构跟 SHA-256 类似（64 轮 Merkle-Damgard），差别在消息扩展和
 * 布尔函数里多了循环移位：
 *   - 消息扩展：W[0..67]、W1[0..63]
 *   - P0(x) = x ^ (x<<<9) ^ (x<<<17)
 *   - P1(x) = x ^ (x<<<15) ^ (x<<<23)
 * 所有加法都是 mod 2^32。
 *
 * 这里只用 uint32_t 做运算，没有查表、没有动态内存，8051 以外的 MCU 都能跑。
 */
#include "sm3.h"

#include <string.h>

#define SM3_ROTL(x, n)  (((x) << (n)) | ((x) >> (32 - (n))))

/* IV = SHA-256 的前 8 个字（GB/T 32905 规定） */
static const uint32_t SM3_IV[8] = {
    0x7380166FU, 0x4914B2B9U, 0x172442D7U, 0xDA8A0600U,
    0xA96F30BCU, 0x163138AAU, 0xE38DEE4DU, 0xB0FB0E4EU
};

static uint32_t sm3_p0(uint32_t x)
{
    return x ^ SM3_ROTL(x, 9) ^ SM3_ROTL(x, 17);
}

static uint32_t sm3_p1(uint32_t x)
{
    return x ^ SM3_ROTL(x, 15) ^ SM3_ROTL(x, 23);
}

/* 压缩函数：把 64 字节分组混进 V（8 个 32 位字） */
static void sm3_compress(uint32_t v[8], const uint8_t block[SM3_BLOCK_LEN])
{
    uint32_t w[68];
    uint32_t w1[64];
    uint32_t a, b, c, d, e, f, g, h;
    int j;

    for (j = 0; j < 16; j++) {
        w[j] = ((uint32_t)block[4 * j + 0] << 24) |
               ((uint32_t)block[4 * j + 1] << 16) |
               ((uint32_t)block[4 * j + 2] << 8) |
               ((uint32_t)block[4 * j + 3]);
    }
    for (j = 16; j < 68; j++) {
        w[j] = sm3_p1(w[j - 16] ^ w[j - 9] ^ SM3_ROTL(w[j - 3], 15)) ^
               SM3_ROTL(w[j - 13], 7) ^ w[j - 6];
    }
    for (j = 0; j < 64; j++) {
        w1[j] = w[j] ^ w[j + 4];
    }

    a = v[0]; b = v[1]; c = v[2]; d = v[3];
    e = v[4]; f = v[5]; g = v[6]; h = v[7];

    for (j = 0; j < 64; j++) {
        /* 常数 Tj 按 j 循环左移（j >= 32 时 j mod 32） */
        uint32_t t = (j < 16) ? 0x79CC4519U : 0x7A879D8AU;
        uint32_t ss1, ss2, tt1, tt2;

        ss1 = SM3_ROTL(SM3_ROTL(a, 12) + e + SM3_ROTL(t, j & 31), 7);
        ss2 = ss1 ^ SM3_ROTL(a, 12);

        tt1 = ((j < 16) ? (a ^ b ^ c) : ((a & b) | (a & c) | (b & c)))
              + d + ss2 + w1[j];
        tt2 = ((j < 16) ? (e ^ f ^ g) : ((e & f) | ((~e) & g)))
              + h + ss1 + w[j];

        d = c;
        c = SM3_ROTL(b, 9);
        b = a;
        a = tt1;
        h = g;
        g = SM3_ROTL(f, 19);
        f = e;
        e = sm3_p0(tt2);
    }

    v[0] ^= a; v[1] ^= b; v[2] ^= c; v[3] ^= d;
    v[4] ^= e; v[5] ^= f; v[6] ^= g; v[7] ^= h;
}

void sm3_init(sm3_ctx_t *ctx)
{
    if (ctx == NULL) {
        return;
    }
    memcpy(ctx->state, SM3_IV, sizeof(SM3_IV));
    ctx->total = 0;
    ctx->buflen = 0;
}

void sm3_update(sm3_ctx_t *ctx, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;

    if (ctx == NULL || data == NULL) {
        return;
    }
    ctx->total += (uint64_t)len;

    /* 先把上次剩下的尾巴凑满 */
    if (ctx->buflen > 0) {
        size_t need = SM3_BLOCK_LEN - ctx->buflen;

        if (len < need) {
            memcpy(ctx->buf + ctx->buflen, p, len);
            ctx->buflen += len;
            return;
        }
        memcpy(ctx->buf + ctx->buflen, p, need);
        sm3_compress(ctx->state, ctx->buf);
        p += need;
        len -= need;
        ctx->buflen = 0;
    }

    /* 整组直接压缩 */
    while (len >= SM3_BLOCK_LEN) {
        sm3_compress(ctx->state, p);
        p += SM3_BLOCK_LEN;
        len -= SM3_BLOCK_LEN;
    }

    if (len > 0) {
        memcpy(ctx->buf, p, len);
        ctx->buflen = len;
    }
}

void sm3_final(sm3_ctx_t *ctx, uint8_t out[SM3_DIGEST_LEN])
{
    uint64_t bits;
    uint8_t pad[SM3_BLOCK_LEN + 8];
    size_t padlen;
    int i;

    if (ctx == NULL || out == NULL) {
        return;
    }

    /* 先补 0x80，再补 0，最后 8 字节大端比特长度 */
    bits = ctx->total * 8U;
    padlen = (ctx->buflen < 56) ? (56 - ctx->buflen) : (120 - ctx->buflen);
    memset(pad, 0, sizeof(pad));
    pad[0] = 0x80;
    for (i = 0; i < 8; i++) {
        pad[padlen + i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    sm3_update(ctx, pad, padlen + 8);

    for (i = 0; i < 8; i++) {
        out[4 * i + 0] = (uint8_t)(ctx->state[i] >> 24);
        out[4 * i + 1] = (uint8_t)(ctx->state[i] >> 16);
        out[4 * i + 2] = (uint8_t)(ctx->state[i] >> 8);
        out[4 * i + 3] = (uint8_t)(ctx->state[i]);
    }
}

void sm3(const uint8_t *data, size_t len, uint8_t out[SM3_DIGEST_LEN])
{
    sm3_ctx_t ctx;

    sm3_init(&ctx);
    sm3_update(&ctx, data, len);
    sm3_final(&ctx, out);
}
