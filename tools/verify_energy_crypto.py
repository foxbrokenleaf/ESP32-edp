# -*- coding: utf-8 -*-
"""交叉验证 main/sm3.c + main/sm2.c（用 gmssl 做参考实现）。

覆盖：
  1. SM3 标准向量（C 程序自测）
  2. 随机长度消息的 SM3：C 结果 == gmssl 结果
  3. 随机标量 k：C 的 k*G == gmssl 的 _kg(k, G)
  4. 随机密钥对：C 加密 -> Python 按 GB/T 32918 解密（KDF 用原始字节，
     C3 校验），密文结构 64+32+klen 字节
  5. 实时签名头：C 生成的 X-AuthToken/X-Signature 直接请求学校接口，
     用 Python 版 fetch_remain 的解析逻辑确认返回 result=1

用法（项目根目录）：
  python tools/verify_energy_crypto.py            # 1~4，纯离线
  python tools/verify_energy_crypto.py --live     # 额外跑 5（要校园网）
"""

import argparse
import os
import random
import secrets
import subprocess
import sys

from gmssl import sm2 as gmssl_sm2, sm3 as gmssl_sm3, func

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "build", "sm_crypto_test.exe")
PUBKEY = (
    "044c964312722be15cdfb97434ca17b5e4bd99df4fca4c2187fcac69377fc2e63a6"
    "1d80fd565f4caf7cf628143da4f3afb7316648a70f829c5750e22cfcf929518"
)
CURVE = gmssl_sm2.CryptSM2(private_key="", public_key="")
G = CURVE.ecc_table["g"]
P = int(CURVE.ecc_table["p"], 16)
N = int(CURVE.ecc_table["n"], 16)


def run(*args):
    out = subprocess.run([EXE, *args], capture_output=True, text=True, check=True)
    return out.stdout.strip()


def build_exe():
    srcs = [
        os.path.join(ROOT, "tools", "sm_crypto_test.c"),
        os.path.join(ROOT, "main", "sm3.c"),
        os.path.join(ROOT, "main", "sm2.c"),
    ]
    cmd = [
        "gcc", "-O2", "-Wall", "-Wextra", "-DSM2_ENABLE_TEST_API",
        "-I", os.path.join(ROOT, "main"), *srcs, "-o", EXE,
    ]
    print("[build]", " ".join(cmd))
    subprocess.run(cmd, check=True)


def kdf(z: bytes, klen: int) -> bytes:
    """GB/T 32918.4 KDF：SM3(z || ct)，ct 为 4 字节大端。"""
    out = b""
    ct = 1
    while len(out) < klen:
        out += bytes.fromhex(gmssl_sm3.sm3_hash(list(z + ct.to_bytes(4, "big"))))
        ct += 1
    return out[:klen]


def test_sm3_vectors():
    assert run("sm3vect").count("PASS") == 3
    print("[ok] SM3 标准向量")


def test_parse():
    """同时跑 XML / 金额解析的单测（main/energy_parse.c）。"""
    exe = os.path.join(ROOT, "build", "test_energy_parse.exe")
    cmd = [
        "gcc", "-O2", "-Wall", "-Wextra",
        "-I", os.path.join(ROOT, "main"),
        os.path.join(ROOT, "tools", "test_energy_parse.c"),
        os.path.join(ROOT, "main", "energy_parse.c"),
        "-o", exe,
    ]
    subprocess.run(cmd, check=True)
    out = subprocess.run([exe], capture_output=True, text=True, check=True)
    assert "RESULT PASS" in out.stdout, out.stdout
    print("[ok] XML / 金额解析单测")

def test_sm3_random():
    for _ in range(20):
        n = random.randrange(0, 300)
        data = secrets.token_bytes(n)
        expect = gmssl_sm3.sm3_hash(list(data))
        got = run("sm3hex", data.hex())
        assert got == expect, (n, got, expect)
    print("[ok] SM3 随机消息 x20")


def test_mul():
    for _ in range(8):
        k = secrets.randbelow(N - 1) + 1
        expect = CURVE._kg(k, G)
        got = run("mul", "%064x" % k)
        assert got == expect, (hex(k), got, expect)
    print("[ok] k*G x8")


def decrypt_standard(cipher_hex: str, d: int) -> bytes:
    """按 GB/T 32918 解密 C1C3C2（C1 不带 04）。"""
    raw = bytes.fromhex(cipher_hex)
    c1 = raw[:64]
    c3 = raw[64:96]
    c2 = raw[96:]
    xy = CURVE._kg(d, c1.hex())
    assert xy and len(xy) == 128, xy
    x2, y2 = bytes.fromhex(xy[:64]), bytes.fromhex(xy[64:])
    t = kdf(x2 + y2, len(c2))
    msg = bytes(a ^ b for a, b in zip(c2, t))
    u = bytes.fromhex(gmssl_sm3.sm3_hash(list(x2 + msg + y2)))
    assert u == c3, "C3 不匹配"
    return msg


def test_encrypt():
    for _ in range(5):
        d = secrets.randbelow(N - 1) + 1
        pub = CURVE._kg(d, G)          # 128 hex，x||y
        assert len(pub) == 128
        msg = secrets.token_bytes(random.randrange(1, 120))
        ct = run("enc", pub, msg.hex())
        # 结构：C1 64B + C3 32B + C2
        assert len(ct) == 2 * (64 + 32 + len(msg)), len(ct)
        assert decrypt_standard(ct, d) == msg
    print("[ok] SM2 加密 -> 标准解密 x5")


def test_token_live():
    import requests
    import xml.etree.ElementTree as ET

    info = __import__("json").loads(run("token"))
    token, ts, sig = info["token"], str(info["ts"]), info["sig"]
    headers = {
        "X-AuthToken": token,
        "X-Timestamp": ts,
        "X-Signature": sig,
        "User-Agent": "Mozilla/5.0",
        "Accept": "application/json, text/plain, */*",
    }
    base = "http://dfjf.wdu.edu.cn/WuHanDongHuUniversity/PurchaseWebService.asmx/"
    r1 = requests.get(base + "getRoomMeterInfo", params={"Room_ID": "00013178"},
                      headers=headers, timeout=20)
    print("[live] getRoomMeterInfo ->", r1.status_code, r1.text[:120].replace("\n", " "))
    assert r1.status_code == 200, r1.status_code
    assert "<result>1</result>" in r1.text
    meter = ET.fromstring(r1.text).findtext(".//{*}meterId")
    assert meter, r1.text
    r2 = requests.get(base + "getReserveHKAM", params={"AmMeter_ID": meter},
                      headers=headers, timeout=20)
    print("[live] getReserveHKAM ->", r2.status_code,
          r2.text[:200].replace("\n", " "))
    assert r2.status_code == 200 and "<result>1</result>" in r2.text
    remain = ET.fromstring(r2.text).findtext(".//{*}remainPower")
    print("[ok] 实时签名头被服务端接受，表内剩余 =", remain)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--live", action="store_true")
    args = ap.parse_args()

    build_exe()
    test_sm3_vectors()
    test_parse()
    test_sm3_random()
    test_mul()
    test_encrypt()
    if args.live:
        test_token_live()
    print("RESULT PASS")


if __name__ == "__main__":
    main()
