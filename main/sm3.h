/*
 * @FilePath: \epd\main\sm3.h
 * @Description: 国密 SM3 杂凑算法（GB/T 32905-2016），纯 C99，不依赖 mbedTLS。
 *
 * 用途：能源易支付接口的 X-Signature = SM3(X-AuthToken + X-Timestamp + secret)，
 *       以及 SM2 加密里的 KDF 和 C3 计算。
 */
#ifndef __SM3_H__
#define __SM3_H__

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 单次摘要 32 字节；分组 64 字节 */
#define SM3_DIGEST_LEN      32
#define SM3_BLOCK_LEN       64

typedef struct {
    uint32_t state[8];              /* 当前链接变量 V */
    uint64_t total;                 /* 已喂入的字节数 */
    uint8_t  buf[SM3_BLOCK_LEN];    /* 未凑满一组的尾巴 */
    size_t   buflen;
} sm3_ctx_t;

void sm3_init(sm3_ctx_t *ctx);
void sm3_update(sm3_ctx_t *ctx, const void *data, size_t len);
void sm3_final(sm3_ctx_t *ctx, uint8_t out[SM3_DIGEST_LEN]);

/* 一次性接口：data -> out（32 字节） */
void sm3(const uint8_t *data, size_t len, uint8_t out[SM3_DIGEST_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* __SM3_H__ */
