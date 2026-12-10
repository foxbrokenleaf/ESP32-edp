/*
 * @FilePath: \epd\tools\sm_crypto_test.c
 * @Description: SM3/SM2 的 PC 端自测程序（gcc 编译，不参与固件）。
 *
 * 用法：
 *   sm_crypto_test sm3vect                       # 跑 SM3 标准向量
 *   sm_crypto_test sm3hex <hex>                  # 打印一段时间字节的 SM3
 *   sm_crypto_test mul <k:64hex>                 # 打印 k*G 的 x||y
 *   sm_crypto_test enc <pub:128hex> <msg:hex>    # 打印 SM2 密文（C1C3C2）
 *   sm_crypto_test token [unix_ts]               # 打印实时签名头（JSON）
 *
 * 编译（项目根目录）：
 *   gcc -O2 -DSM2_ENABLE_TEST_API -I main tools/sm_crypto_test.c main/sm3.c main/sm2.c -o build/sm_crypto_test.exe
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sm3.h"
#include "sm2.h"

/* 与 energy_pay.c / fetch_remain.py 保持一致的服务端参数 */
static const char *EP_PUBKEY_HEX =
    "044c964312722be15cdfb97434ca17b5e4bd99df4fca4c2187fcac69377fc2e63a6"
    "1d80fd565f4caf7cf628143da4f3afb7316648a70f829c5750e22cfcf929518";
static const char *EP_SECRET =
    "Y4Pj05ynAZdYzp0wiXrTzMiANF9xfsP6Fc2Ax3hD5tc1XwyaNXjwTbAaJESD6Jap";

static int hex_val(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t hex_decode(const char *hex, uint8_t *out, size_t out_size)
{
    size_t len = strlen(hex);
    size_t i;

    if ((len & 1U) != 0U || len / 2 > out_size) {
        return 0;
    }
    for (i = 0; i < len / 2; i++) {
        int hi = hex_val(hex[2 * i]);
        int lo = hex_val(hex[2 * i + 1]);

        if (hi < 0 || lo < 0) {
            return 0;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return len / 2;
}

static void print_hex(const uint8_t *buf, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        printf("%02x", buf[i]);
    }
    printf("\n");
}

static int check_vector(const char *name, const uint8_t *msg, size_t len,
                        const char *expect)
{
    uint8_t out[SM3_DIGEST_LEN];
    char hex[SM3_DIGEST_LEN * 2 + 1];
    size_t i;

    sm3(msg, len, out);
    for (i = 0; i < SM3_DIGEST_LEN; i++) {
        static const char digits[] = "0123456789abcdef";

        hex[2 * i] = digits[out[i] >> 4];
        hex[2 * i + 1] = digits[out[i] & 0x0F];
    }
    hex[SM3_DIGEST_LEN * 2] = '\0';

    if (strcmp(hex, expect) != 0) {
        printf("FAIL %s\n  got    %s\n  expect %s\n", name, hex, expect);
        return 0;
    }
    printf("PASS %s\n", name);
    return 1;
}

static int cmd_sm3vect(void)
{
    static const uint8_t abcd64[] =
        "abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd";
    int ok = 1;

    ok &= check_vector("SM3(\"abc\")", (const uint8_t *)"abc", 3,
                       "66c7f0f462eeedd9d1f2d46bdc10e4e24167c4875cf2f7a2297da02b8f4ba8e0");
    ok &= check_vector("SM3(\"abcd\" x16)", abcd64, sizeof(abcd64) - 1,
                       "debe9ff92275b8a138604889c18e5a4d6fdb70e5387e5765293dcba39c0c5732");
    ok &= check_vector("SM3(\"\")", (const uint8_t *)"", 0,
                       "1ab21d8355cfa17f8e61194831e81a8f22bec8c728fefb747ed035eb5082aa2b");
    return ok ? 0 : 1;
}

static int cmd_sm3hex(const char *hex)
{
    uint8_t buf[512];
    uint8_t out[SM3_DIGEST_LEN];
    size_t len = hex_decode(hex, buf, sizeof(buf));

    if (strlen(hex) != 0 && len == 0) {
        fprintf(stderr, "bad hex\n");
        return 2;
    }
    sm3(buf, len, out);
    print_hex(out, sizeof(out));
    return 0;
}

static int cmd_mul(const char *k_hex)
{
    uint8_t k[32];
    uint8_t xy[64];

    if (hex_decode(k_hex, k, sizeof(k)) != sizeof(k)) {
        fprintf(stderr, "k must be 64 hex chars\n");
        return 2;
    }
    if (sm2_test_mul_g(k, xy) != 0) {
        fprintf(stderr, "mul failed\n");
        return 3;
    }
    print_hex(xy, sizeof(xy));
    return 0;
}

static int cmd_enc(const char *pub_hex, const char *msg_hex)
{
    uint8_t pub[SM2_PUBLIC_KEY_LEN];
    uint8_t msg[SM2_MAX_MSG_LEN];
    char out[2 * (64 + 32 + SM2_MAX_MSG_LEN) + 1];
    size_t msg_len = hex_decode(msg_hex, msg, sizeof(msg));

    if (strlen(pub_hex) == 130 && pub_hex[0] == '0' && pub_hex[1] == '4') {
        pub_hex += 2;
    }
    if (hex_decode(pub_hex, pub, sizeof(pub)) != sizeof(pub)) {
        fprintf(stderr, "pub must be 128 hex chars (x||y)\n");
        return 2;
    }
    if (strlen(msg_hex) != 0 && msg_len == 0) {
        fprintf(stderr, "bad msg hex\n");
        return 2;
    }
    if (sm2_encrypt_hex(pub, msg, msg_len, out, sizeof(out)) != 0) {
        fprintf(stderr, "encrypt failed\n");
        return 3;
    }
    printf("%s\n", out);
    return 0;
}

static int cmd_token(const char *ts_arg)
{
    uint8_t pub[SM2_PUBLIC_KEY_LEN];
    char token[2 * (64 + 32 + 128) + 1];
    char signature[SM3_DIGEST_LEN * 2 + 1];
    char signed_buf[512];
    char payload[128];
    uint8_t digest[SM3_DIGEST_LEN];
    long ts = (long)time(NULL);
    int len;
    size_t i;

    if (ts_arg != NULL) {
        ts = strtol(ts_arg, NULL, 10);
    }
    hex_decode(EP_PUBKEY_HEX + 2, pub, sizeof(pub));

    len = snprintf(payload, sizeof(payload),
                   "{\"um\":\"phAPI\",\"pw\":\"phAPI\",\"tm\":%ld}", ts);
    if (sm2_encrypt_hex(pub, (const uint8_t *)payload, (size_t)len,
                        token, sizeof(token)) != 0) {
        fprintf(stderr, "token encrypt failed\n");
        return 3;
    }

    /* X-Signature = SM3(token + ts + secret) */
    snprintf(signed_buf, sizeof(signed_buf), "%s%ld%s", token, ts, EP_SECRET);
    sm3((const uint8_t *)signed_buf, strlen(signed_buf), digest);
    for (i = 0; i < sizeof(digest); i++) {
        static const char digits[] = "0123456789abcdef";

        signature[2 * i] = digits[digest[i] >> 4];
        signature[2 * i + 1] = digits[digest[i] & 0x0F];
    }
    signature[sizeof(signature) - 1] = '\0';

    printf("{\"ts\":%ld,\"token\":\"%s\",\"sig\":\"%s\"}\n", ts, token, signature);
    return 0;
}

int main(int argc, char **argv)
{
    srand((unsigned)time(NULL));

    if (argc < 2) {
        fprintf(stderr, "usage: %s sm3vect|sm3hex|mul|enc|token ...\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "sm3vect") == 0) {
        return cmd_sm3vect();
    }
    if (strcmp(argv[1], "sm3hex") == 0 && argc >= 3) {
        return cmd_sm3hex(argv[2]);
    }
    if (strcmp(argv[1], "mul") == 0 && argc >= 3) {
        return cmd_mul(argv[2]);
    }
    if (strcmp(argv[1], "enc") == 0 && argc >= 4) {
        return cmd_enc(argv[2], argv[3]);
    }
    if (strcmp(argv[1], "token") == 0) {
        return cmd_token(argc >= 3 ? argv[2] : NULL);
    }

    fprintf(stderr, "unknown command\n");
    return 2;
}
