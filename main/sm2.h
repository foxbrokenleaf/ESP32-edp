/*
 * @FilePath: \epd\main\sm2.h
 * @Description: 国密 SM2 公钥加密（GB/T 32918.4-2016），只实现「加密」方向。
 *
 * 为什么自己写：服务端要求的是 C1C3C2、C1 不带 04 前缀的原始密文，
 * mbedTLS 没有 SM2 曲线，gmssl 那套十六进制 KDF 服务端又不认。
 * 这里按标准做：KDF 对 x2||y2 的原始字节做，C1 是 64 字节点。
 *
 * 曲线参数：sm2p256v1（推荐曲线），加密时 k 由随机源生成。
 */
#ifndef __SM2_H__
#define __SM2_H__

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 公钥 x||y 的字节数（不带 04 前缀） */
#define SM2_PUBLIC_KEY_LEN      64
/* 密文最大明文长度（再长要改内部栈缓冲） */
#define SM2_MAX_MSG_LEN         128

/*
 * 随机数填充回调：buf/len 由 SM2 调用，返回 0 表示成功。
 * ESP32 上请注入 esp_random() 的包装；不注入则退回 rand()（仅限主机测试）。
 */
typedef int (*sm2_rng_fn)(uint8_t *buf, size_t len);
void sm2_set_random(sm2_rng_fn fn);

/*
 * SM2 公钥加密。
 *   pub       : 64 字节公钥 x||y（大端，不带 04）
 *   msg/len   : 明文（len <= SM2_MAX_MSG_LEN）
 *   out       : 输出 C1C3C2 的小写十六进制字符串（自动补 '\0'）
 *   out_size  : out 容量，至少 2*(64 + 32 + len) + 1
 * 返回 0 成功；-1 参数不合法（含公钥不在曲线上）；-2 随机数失败。
 */
int sm2_encrypt_hex(const uint8_t pub[SM2_PUBLIC_KEY_LEN],
                    const uint8_t *msg, size_t len,
                    char *out, size_t out_size);

/*
 * 校验公钥是否是曲线上的有效点（x、y < p 且满足曲线方程）。
 * 返回 1 合法，0 非法。
 */
int sm2_public_key_check(const uint8_t pub[SM2_PUBLIC_KEY_LEN]);

#ifdef SM2_ENABLE_TEST_API
/* 主机端测试用：k*G 的仿射坐标（k 为大端 32 字节） */
int sm2_test_mul_g(const uint8_t k_be[32], uint8_t out_xy[64]);
#endif

#ifdef __cplusplus
}
#endif

#endif /* __SM2_H__ */
