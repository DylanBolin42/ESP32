#!/usr/bin/env python3
"""常驻凭据记录格式的独立对拍。

resident_test.c 里的断言用的是 C 侧的偏移常量。如果那些常量本身写错了，
用例会「一致地错」——断言和目标值出自同一份错误理解。所以这里按 ctap2_resident.h
顶部的格式表**另写一份编码器**，把 C 打印出来的字节逐位比一遍：两边对于
"第几个字节是什么"必须完全一致，否则字节序、字段宽度或串拼接位置一定有一边错。

用法：resident_reference.py <resident_test 可执行文件>
"""

import subprocess
import sys

FAILURES = []


def check(cond, msg):
    if not cond:
        FAILURES.append(msg)


# ---------------------------------------------------------------------------
# 按 ctap2_resident.h 的格式表另写一份编码器
# ---------------------------------------------------------------------------

HDR_LEN = 38
PAYLOAD_FIXED = 85
STR_MAX = 64


def be16(v):
    return bytes([(v >> 8) & 0xFF, v & 0xFF])


def be32(v):
    return v.to_bytes(4, "big")


def expected_payload(priv, rp_hash, alg, flags, uid, name, disp, sign_count):
    """载荷：定长前置 85 字节 + user_id ‖ name ‖ displayName"""
    out = bytearray()
    out += priv                                              # 0
    out += rp_hash                                           # 32
    out += be16(alg & 0xFFFF)                                # 64
    out += bytes([flags])                                    # 66
    out += be16(len(uid))                                    # 67
    out += be16(len(name))                                   # 69
    out += be16(len(disp))                                   # 71
    out += be32(sign_count)                                  # 73
    out += b"\x00" * 8                                       # 77 创建时刻
    assert len(out) == PAYLOAD_FIXED, len(out)
    out += uid
    out += name
    out += disp
    return bytes(out)


def expected_header(slot, payload_len, cred_id, iv):
    """记录头：magic / 版本 / flags / 槽位 / 载荷长度 / cred_id / IV"""
    out = bytearray()
    out += b"CRV1"                                           # 0
    out += bytes([0x01])                                     # 4 版本
    out += bytes([0x01])                                     # 5 flags bit0 = rk
    out += be16(slot)                                        # 6
    out += be16(payload_len)                                 # 8
    out += cred_id                                           # 10
    out += iv                                                # 26
    assert len(out) == HDR_LEN, len(out)
    return bytes(out)


def expected_resident_id(slot, rnd):
    """常驻 ID：标记(1) ‖ 槽位(2, 大端) ‖ 随机(13)"""
    return bytes([0x02]) + be16(slot) + rnd


# ---------------------------------------------------------------------------
# 从 C 侧输出取 DUMP 行
# ---------------------------------------------------------------------------

def parse_dumps(text):
    dumps = {}
    for line in text.splitlines():
        if not line.startswith("DUMP "):
            continue
        label, _, hexstr = line[len("DUMP "):].partition("=")
        dumps[label] = bytes.fromhex(hexstr)
    return dumps


def main():
    exe = sys.argv[1]
    proc = subprocess.run([exe], capture_output=True, text=True)
    out = proc.stdout + proc.stderr

    if proc.returncode != 0:
        # C 侧的用例已经失败了，先把它的失败打出来，别用对拍结果掩盖它
        print(out)
        check(False, f"resident_test 退出码 {proc.returncode}")

    dumps = parse_dumps(out)
    for label in ("payload", "hdr", "id"):
        check(label in dumps, f"缺少 DUMP {label} 行")

    if FAILURES:
        return report()

    # ---- 载荷 ----
    priv = bytes(range(0x01, 0x21))
    rp_hash = bytes(range(0x21, 0x41))
    uid = bytes([0x11, 0x22, 0x33, 0x44])
    name = b"alice"
    disp = b"Alice Wong"
    want = expected_payload(priv, rp_hash, -7, 0x01, uid, name, disp, 7)
    got = dumps["payload"]
    check(got == want, "载荷与独立实现不符\n  期望 %s\n  实际 %s"
          % (want.hex(), got.hex()))
    check(len(got) == PAYLOAD_FIXED + len(uid) + len(name) + len(disp),
          "载荷长度应为 %d，实际 %d" % (PAYLOAD_FIXED + len(uid) + len(name) + len(disp), len(got)))

    # ---- 记录头 ----
    cred_id = b"\x5a" * 16
    iv = b"\xc3" * 12
    want_hdr = expected_header(3, len(got), cred_id, iv)
    got_hdr = dumps["hdr"]
    check(got_hdr == want_hdr, "记录头与独立实现不符\n  期望 %s\n  实际 %s"
          % (want_hdr.hex(), got_hdr.hex()))

    # 头里的载荷长度必须正好等于载荷的实际长度，否则解封时会读越界或读不全
    check(int.from_bytes(got_hdr[8:10], "big") == len(got),
          "头里的载荷长度与载荷实际长度不符")

    # ---- 常驻 ID ----
    want_id = expected_resident_id(55, bytes(range(0xA0, 0xAD)))
    got_id = dumps["id"]
    check(got_id == want_id, "常驻 ID 与独立实现不符\n  期望 %s\n  实际 %s"
          % (want_id.hex(), got_id.hex()))
    check(len(got_id) == 16, "常驻 ID 应为 16 字节")
    check(len(got_id) != 93, "常驻 ID 不得与无状态 ID 同长（否则长度分流失效）")

    return report()


def report():
    if FAILURES:
        for f in FAILURES:
            print("  FAIL  " + f)
        print(f"\n独立实现对拍失败 {len(FAILURES)} 项")
        return 1
    print("  记录格式与独立实现逐字节一致（载荷 / 记录头 / 常驻 ID）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
