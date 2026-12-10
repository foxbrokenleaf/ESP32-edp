/*
 * @FilePath: \epd\main\sm2.c
 * @Description: SM2 公钥加密实现（sm2p256v1 推荐曲线，GB/T 32918.4-2016）。
 *
 * 实现要点（对照 Python 版 fetch_remain.py 的逆向结论）：
 *   1. 素数域用 8 个 uint32_t 小端肢表示，模乘用 Montgomery 乘法；
 *      sm2p256v1 的素数 p 末 32 位是全 1，所以 n0 = -p^(-1) mod 2^32 = 1，
 *      Montgomery 归约里的 m 直接就是 t[0]，省掉一次乘法。
 *   2. 点乘用 Jacobian 坐标 + 从左到右二进制展开（double-and-add），
 *      256 次倍点 + 约 128 次点加，最后只做 1 次求逆（费马小定理）。
 *   3. KDF 按 GB/T 32918 对 x2||y2 的原始字节做 SM3(z||ct)，不是十六进制字符串，
 *      这是 Python 版被 403 的关键坑。
 *   4. 输出 C1C3C2 的十六进制，C1 为 64 字节（x1||y1），不带 04。
 */
#include "sm2.h"
#include "sm3.h"

#include <stdlib.h>
#include <string.h>

/* ========================= 256 位整数 ========================= */

/* 8 x 32 位小端肢：v[0] 是最低 32 位 */
typedef struct {
    uint32_t v[8];
} u256;

/* Jacobian 坐标点：x = X/Z^2, y = Y/Z^3；Z = 0 表示无穷远点 */
typedef struct {
    u256 x, y, z;
} ec_point;

/* 曲线参数（大端书写，这里按小端肢展开） */
static const u256 FE_P = {{
    0xFFFFFFFFU, 0xFFFFFFFFU, 0x00000000U, 0xFFFFFFFFU,
    0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFEU
}};
static const u256 FE_N = {{
    0x39D54123U, 0x53BBF409U, 0x21C6052BU, 0x7203DF6BU,
    0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFEU
}};
static const u256 FE_B = {{
    0x4D940E93U, 0xDDBCBD41U, 0x15AB8F92U, 0xF39789F5U,
    0xCF6509A7U, 0x4D5A9E4BU, 0x9D9F5E34U, 0x28E9FA9EU
}};
static const u256 FE_GX = {{
    0x334C74C7U, 0x715A4589U, 0xF2660BE1U, 0x8FE30BBFU,
    0x6A39C994U, 0x5F990446U, 0x1F198119U, 0x32C4AE2CU
}};
static const u256 FE_GY = {{
    0x2139F0A0U, 0x02DF32E5U, 0xC62A4740U, 0xD0A9877CU,
    0x6B692153U, 0x59BDCEE3U, 0xF4F6779CU, 0xBC3736A2U
}};
/* R^2 mod p，R = 2^256，用于普通数 -> Montgomery 域 */
static const u256 FE_R2 = {{
    0x00000003U, 0x00000002U, 0xFFFFFFFFU, 0x00000002U,
    0x00000001U, 0x00000001U, 0x00000002U, 0x00000004U
}};
/* p - 2，求逆用的指数 */
static const u256 FE_PM2 = {{
    0xFFFFFFFDU, 0xFFFFFFFFU, 0x00000000U, 0xFFFFFFFFU,
    0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFEU
}};
/* Montgomery 域的 1 = R mod p */
static const u256 FE_ONE_M = {{
    0x00000001U, 0x00000000U, 0xFFFFFFFFU, 0x00000000U,
    0x00000000U, 0x00000000U, 0x00000000U, 0x00000001U
}};
/* 普通域的 1 */
static const u256 FE_ONE_N = {{ 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U }};

static int u256_is_zero(const u256 *a)
{
    int i;

    for (i = 0; i < 8; i++) {
        if (a->v[i] != 0U) {
            return 0;
        }
    }
    return 1;
}

static int u256_cmp(const u256 *a, const u256 *b)
{
    int i;

    for (i = 7; i >= 0; i--) {
        if (a->v[i] != b->v[i]) {
            return (a->v[i] > b->v[i]) ? 1 : -1;
        }
    }
    return 0;
}

/* r = a + b，返回进位 */
static uint32_t u256_add_raw(u256 *r, const u256 *a, const u256 *b)
{
    uint64_t c = 0;
    int i;

    for (i = 0; i < 8; i++) {
        c += (uint64_t)a->v[i] + b->v[i];
        r->v[i] = (uint32_t)c;
        c >>= 32;
    }
    return (uint32_t)c;
}

/* r = a - b，返回借位 */
static uint32_t u256_sub_raw(u256 *r, const u256 *a, const u256 *b)
{
    uint64_t borrow = 0;
    int i;

    for (i = 0; i < 8; i++) {
        uint64_t d = (uint64_t)a->v[i] - b->v[i] - borrow;

        r->v[i] = (uint32_t)d;
        borrow = (d >> 32) & 1U;
    }
    return (uint32_t)borrow;
}

/* ========================= 模 p 运算 ========================= */

/* r = (a + b) mod p */
static void fe_add(u256 *r, const u256 *a, const u256 *b)
{
    uint32_t carry = u256_add_raw(r, a, b);

    if (carry != 0U || u256_cmp(r, &FE_P) >= 0) {
        u256 t;

        (void)u256_sub_raw(&t, r, &FE_P);
        *r = t;
    }
}

/* r = (a - b) mod p */
static void fe_sub(u256 *r, const u256 *a, const u256 *b)
{
    uint32_t borrow = u256_sub_raw(r, a, b);

    if (borrow != 0U) {
        u256 t;

        (void)u256_add_raw(&t, r, &FE_P);
        *r = t;
    }
}

/*
 * Montgomery 乘法：r = a * b * R^(-1) mod p
 * CIOS 算法（HAC 14.36），肢数 s = 8。
 */
static void fe_mul(u256 *r, const u256 *a, const u256 *b)
{
    uint32_t t[10];
    uint64_t c;
    int i, j;

    memset(t, 0, sizeof(t));

    for (i = 0; i < 8; i++) {
        /* t = t + a * b[i] */
        c = 0;
        for (j = 0; j < 8; j++) {
            c += (uint64_t)t[j] + (uint64_t)a->v[j] * b->v[i];
            t[j] = (uint32_t)c;
            c >>= 32;
        }
        c += t[8];
        t[8] = (uint32_t)c;
        t[9] = (uint32_t)(c >> 32);

        /* t = (t + m * p) / 2^32，m = t[0] * n0 = t[0]（n0 = 1） */
        {
            uint32_t m = t[0];

            c = (uint64_t)t[0] + (uint64_t)m * FE_P.v[0];
            c >>= 32;
            for (j = 1; j < 8; j++) {
                c += (uint64_t)t[j] + (uint64_t)m * FE_P.v[j];
                t[j - 1] = (uint32_t)c;
                c >>= 32;
            }
            c += t[8];
            t[7] = (uint32_t)c;
            c >>= 32;
            c += t[9];
            t[8] = (uint32_t)c;
        }
    }

    /* 结果在 t[0..8]（< 2p），必要时减 p */
    for (;;) {
        u256 tmp;
        uint64_t borrow;
        int k;

        memcpy(tmp.v, t, sizeof(tmp.v));
        if (t[8] == 0U && u256_cmp(&tmp, &FE_P) < 0) {
            break;
        }
        borrow = 0;
        for (k = 0; k < 8; k++) {
            uint64_t d = (uint64_t)t[k] - FE_P.v[k] - borrow;

            t[k] = (uint32_t)d;
            borrow = (d >> 32) & 1U;
        }
        t[8] = (uint32_t)(t[8] - borrow);
    }

    memcpy(r->v, t, sizeof(r->v));
}

static void fe_sqr(u256 *r, const u256 *a)
{
    fe_mul(r, a, a);
}

static int fe_is_zero(const u256 *a)
{
    return u256_is_zero(a);
}

/* 普通数 -> Montgomery 域 */
static void fe_to_mont(u256 *r, const u256 *a)
{
    fe_mul(r, a, &FE_R2);
}

/* Montgomery 域 -> 普通数 */
static void fe_from_mont(u256 *r, const u256 *a)
{
    fe_mul(r, a, &FE_ONE_N);
}

/* r = a^(-1) mod p（费马小定理 a^(p-2)） */
static void fe_inv(u256 *r, const u256 *a)
{
    u256 res = FE_ONE_M;
    u256 base = *a;
    int i;

    for (i = 255; i >= 0; i--) {
        fe_sqr(&res, &res);
        if ((FE_PM2.v[i >> 5] >> (i & 31)) & 1U) {
            fe_mul(&res, &res, &base);
        }
    }
    *r = res;
}

/* ========================= 字节序 ========================= */

static void u256_from_bytes(u256 *r, const uint8_t b[32])
{
    int i;

    for (i = 0; i < 8; i++) {
        r->v[7 - i] = ((uint32_t)b[4 * i + 0] << 24) |
                      ((uint32_t)b[4 * i + 1] << 16) |
                      ((uint32_t)b[4 * i + 2] << 8) |
                      ((uint32_t)b[4 * i + 3]);
    }
}

static void u256_to_bytes(uint8_t b[32], const u256 *a)
{
    int i;

    for (i = 0; i < 8; i++) {
        uint32_t w = a->v[7 - i];

        b[4 * i + 0] = (uint8_t)(w >> 24);
        b[4 * i + 1] = (uint8_t)(w >> 16);
        b[4 * i + 2] = (uint8_t)(w >> 8);
        b[4 * i + 3] = (uint8_t)(w);
    }
}

/* ========================= 椭圆曲线点运算 ========================= */

static void point_set_infinity(ec_point *p)
{
    memset(p, 0, sizeof(*p));
}

static void point_from_affine(ec_point *p, const u256 *x, const u256 *y)
{
    fe_to_mont(&p->x, x);
    fe_to_mont(&p->y, y);
    p->z = FE_ONE_M;
}

/* r = 2 * p（Jacobian，a = -3 专用公式 dbl-2001-b） */
static void point_double(ec_point *r, const ec_point *p)
{
    u256 delta, gamma, beta, alpha, t1, t2, x3, y3, z3;

    if (fe_is_zero(&p->z)) {
        *r = *p;                        /* 无穷远点加倍还是无穷远点 */
        return;
    }

    fe_sqr(&delta, &p->z);              /* Z1^2 */
    fe_sqr(&gamma, &p->y);              /* Y1^2 */
    fe_mul(&beta, &p->x, &gamma);       /* X1 * Y1^2 */

    /* alpha = 3 * (X1 - delta) * (X1 + delta) */
    fe_sub(&t1, &p->x, &delta);
    fe_add(&t2, &p->x, &delta);
    fe_mul(&t1, &t1, &t2);
    fe_add(&alpha, &t1, &t1);
    fe_add(&alpha, &alpha, &t1);

    /* X3 = alpha^2 - 8 * beta */
    fe_sqr(&x3, &alpha);
    fe_add(&t1, &beta, &beta);          /* 2 beta */
    fe_add(&t1, &t1, &t1);              /* 4 beta */
    fe_add(&t1, &t1, &t1);              /* 8 beta */
    fe_sub(&x3, &x3, &t1);

    /* Z3 = (Y1 + Z1)^2 - gamma - delta */
    fe_add(&t1, &p->y, &p->z);
    fe_sqr(&t1, &t1);
    fe_sub(&t1, &t1, &gamma);
    fe_sub(&z3, &t1, &delta);

    /* Y3 = alpha * (4 beta - X3) - 8 * gamma^2 */
    fe_add(&t1, &beta, &beta);          /* 2 beta */
    fe_add(&t1, &t1, &t1);              /* 4 beta */
    fe_sub(&t1, &t1, &x3);
    fe_mul(&t1, &alpha, &t1);
    fe_sqr(&t2, &gamma);
    fe_add(&t2, &t2, &t2);              /* 2 gamma^2 */
    fe_add(&t2, &t2, &t2);              /* 4 gamma^2 */
    fe_add(&t2, &t2, &t2);              /* 8 gamma^2 */
    fe_sub(&y3, &t1, &t2);

    r->x = x3;
    r->y = y3;
    r->z = z3;
}

/* r = p + q（Jacobian，add-2007-bl） */
static void point_add(ec_point *r, const ec_point *p, const ec_point *q)
{
    u256 z1z1, z2z2, u1, u2, s1, s2, h, rr, i, j, v, t, x3, y3, z3, t2;

    if (fe_is_zero(&p->z)) {
        *r = *q;
        return;
    }
    if (fe_is_zero(&q->z)) {
        *r = *p;
        return;
    }

    fe_sqr(&z1z1, &p->z);
    fe_sqr(&z2z2, &q->z);
    fe_mul(&u1, &p->x, &z2z2);
    fe_mul(&u2, &q->x, &z1z1);
    fe_mul(&s1, &p->y, &q->z);
    fe_mul(&s1, &s1, &z2z2);
    fe_mul(&s2, &q->y, &p->z);
    fe_mul(&s2, &s2, &z1z1);

    fe_sub(&h, &u2, &u1);
    fe_sub(&rr, &s2, &s1);

    if (fe_is_zero(&h)) {
        if (fe_is_zero(&rr)) {
            point_double(r, p);         /* 两点重合 */
        } else {
            point_set_infinity(r);      /* 互为逆元 */
        }
        return;
    }

    fe_add(&t, &h, &h);                 /* 2H */
    fe_sqr(&i, &t);                     /* I = 4H^2 */
    fe_mul(&j, &h, &i);                 /* J = H*I */
    fe_add(&t, &rr, &rr);               /* r = 2*(S2-S1) */
    fe_mul(&v, &u1, &i);                /* V = U1*I */

    /* X3 = r^2 - J - 2V */
    fe_sqr(&x3, &t);
    fe_sub(&x3, &x3, &j);
    fe_add(&t2, &v, &v);
    fe_sub(&x3, &x3, &t2);

    /* Y3 = r*(V - X3) - 2*S1*J */
    fe_sub(&t2, &v, &x3);
    fe_mul(&y3, &t, &t2);
    fe_mul(&t2, &s1, &j);
    fe_add(&t2, &t2, &t2);
    fe_sub(&y3, &y3, &t2);

    /* Z3 = ((Z1 + Z2)^2 - Z1Z1 - Z2Z2) * H */
    fe_add(&z3, &p->z, &q->z);
    fe_sqr(&z3, &z3);
    fe_sub(&z3, &z3, &z1z1);
    fe_sub(&z3, &z3, &z2z2);
    fe_mul(&z3, &z3, &h);

    r->x = x3;
    r->y = y3;
    r->z = z3;
}

/* k * base（从左到右二进制展开） */
static void ec_scalar_mul(ec_point *r, const u256 *k, const ec_point *base)
{
    ec_point acc;
    int i;

    point_set_infinity(&acc);
    for (i = 255; i >= 0; i--) {
        point_double(&acc, &acc);
        if ((k->v[i >> 5] >> (i & 31)) & 1U) {
            point_add(&acc, &acc, base);
        }
    }
    *r = acc;
}

/* Jacobian -> 仿射坐标（普通域），失败返回 -1（无穷远点） */
static int point_to_affine(const ec_point *p, u256 *x, u256 *y)
{
    u256 zi, zi2, zi3, xm, ym;

    if (fe_is_zero(&p->z)) {
        return -1;
    }
    fe_inv(&zi, &p->z);
    fe_sqr(&zi2, &zi);
    fe_mul(&zi3, &zi2, &zi);
    fe_mul(&xm, &p->x, &zi2);
    fe_mul(&ym, &p->y, &zi3);
    fe_from_mont(x, &xm);
    fe_from_mont(y, &ym);
    return 0;
}

/* ========================= 随机数 / 工具 ========================= */

static sm2_rng_fn g_rng = NULL;

void sm2_set_random(sm2_rng_fn fn)
{
    g_rng = fn;
}

static int sm2_fill_random(uint8_t *buf, size_t len)
{
    size_t i;

    if (g_rng != NULL) {
        return g_rng(buf, len);
    }
    /* 没有注入随机源时退回 rand()：只适合主机自测，ESP32 上必须注入 esp_random */
    for (i = 0; i < len; i++) {
        buf[i] = (uint8_t)(rand() & 0xFF);
    }
    return 0;
}

/* 生成 [1, n-1] 的标量 */
static int rand_scalar(u256 *k)
{
    uint8_t b[32];
    int tries;

    for (tries = 0; tries < 64; tries++) {
        if (sm2_fill_random(b, sizeof(b)) != 0) {
            return -1;
        }
        u256_from_bytes(k, b);
        if (!u256_is_zero(k) && u256_cmp(k, &FE_N) < 0) {
            return 0;
        }
    }
    return -1;
}

static void hex_encode(char *dst, const uint8_t *src, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;

    for (i = 0; i < len; i++) {
        dst[2 * i] = hex[src[i] >> 4];
        dst[2 * i + 1] = hex[src[i] & 0x0FU];
    }
}

/* KDF：out = SM3(z || ct) 串接，ct 为 4 字节大端计数器（GB/T 32918.4 6.1） */
static void sm2_kdf(const uint8_t *z, size_t zlen, uint8_t *out, size_t outlen)
{
    uint8_t digest[32];
    uint32_t ct = 1;
    size_t off = 0;

    while (off < outlen) {
        sm3_ctx_t ctx;
        uint8_t counter[4];
        size_t n;

        counter[0] = (uint8_t)(ct >> 24);
        counter[1] = (uint8_t)(ct >> 16);
        counter[2] = (uint8_t)(ct >> 8);
        counter[3] = (uint8_t)(ct);

        sm3_init(&ctx);
        sm3_update(&ctx, z, zlen);
        sm3_update(&ctx, counter, sizeof(counter));
        sm3_final(&ctx, digest);

        n = outlen - off;
        if (n > sizeof(digest)) {
            n = sizeof(digest);
        }
        memcpy(out + off, digest, n);
        off += n;
        ct++;
    }
}

/* ========================= 对外接口 ========================= */

int sm2_public_key_check(const uint8_t pub[SM2_PUBLIC_KEY_LEN])
{
    u256 x, y, xm, ym, lhs, rhs, t;

    if (pub == NULL) {
        return 0;
    }
    u256_from_bytes(&x, pub);
    u256_from_bytes(&y, pub + 32);
    if (u256_cmp(&x, &FE_P) >= 0 || u256_cmp(&y, &FE_P) >= 0) {
        return 0;
    }
    if (u256_is_zero(&x) && u256_is_zero(&y)) {
        return 0;
    }

    fe_to_mont(&xm, &x);
    fe_to_mont(&ym, &y);

    fe_sqr(&lhs, &ym);                  /* y^2 */
    fe_sqr(&t, &xm);
    fe_mul(&rhs, &t, &xm);              /* x^3 */
    fe_add(&t, &xm, &xm);
    fe_add(&t, &t, &xm);                /* 3x，等价于 a*x，a = p-3 = -3 */
    fe_sub(&rhs, &rhs, &t);
    fe_to_mont(&t, &FE_B);
    fe_add(&rhs, &rhs, &t);             /* x^3 - 3x + b */

    return (memcmp(lhs.v, rhs.v, sizeof(lhs.v)) == 0) ? 1 : 0;
}

int sm2_encrypt_hex(const uint8_t pub[SM2_PUBLIC_KEY_LEN],
                    const uint8_t *msg, size_t len,
                    char *out, size_t out_size)
{
    u256 k, x1, y1, x2, y2;
    ec_point g, pb, c1p, sp;
    uint8_t z[64];
    uint8_t c1[64];
    uint8_t c2[SM2_MAX_MSG_LEN];
    uint8_t c3[32];
    int tries;
    size_t i;

    if (pub == NULL || msg == NULL || out == NULL || len > SM2_MAX_MSG_LEN) {
        return -1;
    }
    if (out_size < 2U * (64U + 32U + len) + 1U) {
        return -1;
    }
    if (sm2_public_key_check(pub) != 1) {
        return -1;
    }

    point_from_affine(&g, &FE_GX, &FE_GY);
    {
        u256 px, py;

        u256_from_bytes(&px, pub);
        u256_from_bytes(&py, pub + 32);
        point_from_affine(&pb, &px, &py);
    }

    for (tries = 0; tries < 8; tries++) {
        /* 1) C1 = k*G */
        if (rand_scalar(&k) != 0) {
            return -2;
        }
        ec_scalar_mul(&c1p, &k, &g);
        if (point_to_affine(&c1p, &x1, &y1) != 0) {
            continue;                   /* 概率为 0，形式上重试 */
        }

        /* 2) (x2, y2) = k*P_B */
        ec_scalar_mul(&sp, &k, &pb);
        if (point_to_affine(&sp, &x2, &y2) != 0) {
            continue;
        }

        u256_to_bytes(c1, &x1);
        u256_to_bytes(c1 + 32, &y1);
        u256_to_bytes(z, &x2);
        u256_to_bytes(z + 32, &y2);

        /* 3) t = KDF(x2||y2, klen)，全 0 则换 k 重来 */
        {
            uint8_t t[SM2_MAX_MSG_LEN];
            int all_zero = 1;

            sm2_kdf(z, sizeof(z), t, len);
            for (i = 0; i < len; i++) {
                if (t[i] != 0U) {
                    all_zero = 0;
                }
                c2[i] = (uint8_t)(msg[i] ^ t[i]);
            }
            if (all_zero) {
                continue;
            }
        }

        /* 4) C3 = SM3(x2 || M || y2) */
        {
            sm3_ctx_t ctx;

            sm3_init(&ctx);
            sm3_update(&ctx, z, 32);
            sm3_update(&ctx, msg, len);
            sm3_update(&ctx, z + 32, 32);
            sm3_final(&ctx, c3);
        }

        /* 5) 输出 C1C3C2 十六进制 */
        hex_encode(out, c1, sizeof(c1));
        hex_encode(out + 2 * sizeof(c1), c3, sizeof(c3));
        hex_encode(out + 2 * (sizeof(c1) + sizeof(c3)), c2, len);
        out[2U * (sizeof(c1) + sizeof(c3) + len)] = '\0';
        return 0;
    }

    return -2;
}

#ifdef SM2_ENABLE_TEST_API
int sm2_test_mul_g(const uint8_t k_be[32], uint8_t out_xy[64])
{
    u256 k, x, y;
    ec_point g, r;

    u256_from_bytes(&k, k_be);
    if (u256_is_zero(&k) || u256_cmp(&k, &FE_N) >= 0) {
        return -1;
    }
    point_from_affine(&g, &FE_GX, &FE_GY);
    ec_scalar_mul(&r, &k, &g);
    if (point_to_affine(&r, &x, &y) != 0) {
        return -1;
    }
    u256_to_bytes(out_xy, &x);
    u256_to_bytes(out_xy + 32, &y);
    return 0;
}
#endif
