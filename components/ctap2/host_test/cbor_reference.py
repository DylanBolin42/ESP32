#!/usr/bin/env python3
"""
cbor_min.c 的独立实现对照测试。

用 cbor2（一份完全独立的 CBOR 实现）产生"标准答案"，再拿 cbor_min 的输出
与之逐字节比对。这样验证的是"是否符合 CBOR 规范"，而不是"自己是否自洽"——
后者对自研编解码器毫无意义。

用法: cbor_reference.py <cbor_host_test 可执行文件路径>
"""

import subprocess
import sys

try:
    import cbor2
except ImportError:
    sys.exit("需要 cbor2: pip install cbor2")

BIN = sys.argv[1] if len(sys.argv) > 1 else "./cbor_host_test"

AAGUID = bytes([0x45, 0x53, 0x50, 0x33, 0x2D, 0x53, 0x33, 0x50,
                0x61, 0x73, 0x73, 0x6B, 0x65, 0x79, 0x21, 0x00])

failures = []
checks = 0


def run(*args):
    r = subprocess.run([BIN, *args], capture_output=True, text=True)
    if r.returncode not in (0, 1):
        raise RuntimeError(f"{args} 退出码 {r.returncode}: {r.stderr}")
    return r.stdout.strip()


def check(label, got, want):
    global checks
    checks += 1
    if got != want:
        failures.append((label, got, want))


# --------------------------------------------------------------------------
# 规范化文本形式：与 C 侧 dump() 的输出格式必须完全一致
# --------------------------------------------------------------------------

def dump(o):
    # bool 必须在 int 之前判断——Python 里 bool 是 int 的子类
    if isinstance(o, bool):
        return "T" if o else "F"
    if o is None:
        return "Z"
    if isinstance(o, int):
        return f"u{o}" if o >= 0 else f"n{o}"
    if isinstance(o, bytes):
        return "b" + o.hex() + "e"
    if isinstance(o, str):
        return "t" + o + "e"
    if isinstance(o, list):
        return "[" + "".join(dump(x) for x in o) + "]"
    if isinstance(o, dict):
        return "{" + "".join(dump(k) + dump(v) for k, v in o.items()) + "}"
    raise TypeError(f"不支持的测试对象类型: {type(o)}")


# --------------------------------------------------------------------------
# 1. 编码对拍：同一结构，cbor_min 与 cbor2(canonical) 必须字节一致
# --------------------------------------------------------------------------

ENCODE_CASES = {
    "getinfo": {1: ["FIDO_2_0", "U2F_V2"], 3: AAGUID,
                4: {"rk": False, "up": True, "uv": False}},
    # COSE_Key(ES256)：整数键含负键，最易暴露键序校验的边界
    "cose": {1: 2, 3: -7, -1: 1,
             -2: bytes(0xA0 + i for i in range(32)),
             -3: bytes(0x50 + i for i in range(32))},
    # 300 字节 → 触发 2 字节长度头
    "long": bytes(i & 0xFF for i in range(300)),
    # 30 项映射 → 长度头从 1 字节增长为 2 字节，覆盖编码器里唯一的 memmove 路径
    "bigmap": {k: k * 100 for k in range(30)},
    "bigarray": list(range(30)),
}

for name, obj in ENCODE_CASES.items():
    want = cbor2.dumps(obj, canonical=True).hex()
    check(f"enc/{name}", run("enc", name), want)


# --------------------------------------------------------------------------
# 2. 解码对拍：cbor2 编码，cbor_min 解码，规范化文本必须一致
# --------------------------------------------------------------------------

DECODE_CASES = [
    # 整数边界的完整跨度：内联 / 1 / 2 / 4 / 8 字节四种长度头
    {0: 0, 1: 23, 2: 24, 3: 255, 4: 256, 5: 65535, 6: 65536,
     7: 2**32 - 1, 8: 2**32, 9: 2**64 - 1},
    # 负整数边界
    [-1, -24, -25, -256, -257, -65536, -65537],
    # 文本串边界
    ["", "a", "x" * 23, "y" * 24, "z" * 300],
    # 字节串边界
    [b"", b"\x00", bytes(i & 0xFF for i in range(200))],
    # 布尔与 null
    [True, False, None],
    # 嵌套
    {"nested": {"a": [1, [2, [3]]]}},
    # 混合键类型
    {1: "int-key", "s": -1, -2: b"\xde\xad"},
]

for i, obj in enumerate(DECODE_CASES):
    blob = cbor2.dumps(obj, canonical=True)
    # dump 的对象取"编码后再解码"的结果，确保键序与 C 侧看到的完全一致
    want = dump(cbor2.loads(blob))
    got = run("dec", blob.hex())
    check(f"dec/{i}", got, want)


# --------------------------------------------------------------------------
# 3. 负例：这些输入必须被拒绝
# --------------------------------------------------------------------------

NEGATIVE_CASES = [
    ("不定长数组",          "9f01ff"),
    ("不定长映射",          "bf0102ff"),
    ("保留附加信息 28",     "1c"),
    ("保留附加信息 30",     "1e"),
    ("不定长整数头",        "1f"),
    ("截断的 uint32",       "1a0000"),
    ("截断的 uint64",       "1b00000000"),
    ("映射条目数为奇数",    "a101"),
    ("字节串长度越界",      "5820" + "00" * 4),
    ("文本串长度越界",      "7820" + "41" * 4),
    ("尾随垃圾数据",        "0101"),
    ("语义标签(主类型 6)",  "c001"),
    ("简单值 23 未定义",    "f7"),
    # CBOR 能表示的最小负整数是 -2^64，超出 int64 范围。本解码器只暴露
    # int64 接口，因此必须拒绝而不是静默截断。CTAP2 里负整数只用作 COSE
    # 标签与算法号（-1/-2/-3/-7/-257 之类），远在范围内，不受影响。
    ("超出 int64 的负整数", "3bffffffffffffffff"),
]

for label, blob in NEGATIVE_CASES:
    out = run("neg", blob)
    check(f"neg/{label}", out.rsplit(" ", 1)[-1], "REJECT")


# --------------------------------------------------------------------------
# 4. 正例：这些必须被接受
# --------------------------------------------------------------------------

POSITIVE_CASES = [
    ("空数组",       "80"),
    ("空映射",       "a0"),
    ("单个整数",     "00"),
    ("最大 uint64",  "1bffffffffffffffff"),
    ("最小 int64",   "3b7fffffffffffffff"),
    ("true",         "f5"),
    ("false",        "f4"),
    ("null",         "f6"),
    ("空字节串",     "40"),
    ("空文本串",     "60"),
]

for label, blob in POSITIVE_CASES:
    out = run("neg", blob)
    check(f"pos/{label}", out.rsplit(" ", 1)[-1], "OK")


# --------------------------------------------------------------------------

print(f"共 {checks} 项检查")
if failures:
    print(f"\n失败 {len(failures)} 项：")
    for label, got, want in failures:
        print(f"  [{label}]")
        print(f"    实际: {got}")
        print(f"    期望: {want}")
    sys.exit(1)

print("全部通过")
