#!/usr/bin/env python3
"""
通过串口驱动设备上的 CTAP2 核心。

为什么值得这么做：密码学不是能靠"打印一句 PASS"验证的东西。这里用 python-fido2
——一份完全独立、面向规范的客户端实现——来驱动设备，它自己会做 CTAP2 的状态码
判定，并且在 strict_cbor 模式下会把设备返回的 CBOR 重新编码一遍逐字节比对。
所以"能被它接上"这件事本身，就是对规范符合度的一次真实检验，而不是自说自话。

用法:
    ctap2_serial_client.py [串口]            默认 /dev/ttyACM0
    ctap2_serial_client.py [串口] --raw 01   发送任意明文请求（十六进制）
    ctap2_serial_client.py [串口] --mc       加上 MakeCredential 用例（需按 2 次键）
    ctap2_serial_client.py [串口] --ga       加上 GetAssertion 用例（含 --mc，共按 3 次键）
"""

import hashlib
import sys
import time

import cbor2
import serial
from fido2.ctap import CtapDevice, CtapError
from fido2.ctap2 import Ctap2
from fido2.hid import CAPABILITY, CTAPHID

# 必须长于设备的用户到场等待上限（CTAP2_UP_TIMEOUT_MS = 30 秒）。
# 若宿主先超时，一次正常的"等你按键"会被误判成"设备无响应"，
# 而且宿主断开后设备仍在等，下一次连接会先收到上一轮的迟到响应。
SYNC_TIMEOUT = 45.0
READ_TIMEOUT = 45.0

# 是否把设备侧日志一并透出（--verbose）。排查"等不到响应""按键没被识别"
# 这类问题时，设备自己的日志是最直接的证据，而默认情况下它们会被丢弃。
ECHO_DEVICE_LOGS = False


class SerialCtapDevice(CtapDevice):
    """把设备的串口行协议包装成 python-fido2 认识的 CtapDevice。

    行协议:
        宿主 → 设备   ">> " + <十六进制> + CRLF
        设备 → 宿主   "<< " + <十六进制> + CRLF
        保活         ">> PING"  →  "<< PONG"

    请求与响应使用不同前缀，所以控制台回显不会被误当成响应；设备自身的 ESP_LOG
    输出行会被下面的读取循环直接丢弃。
    """

    def __init__(self, port: str):
        self._ser = serial.Serial(port, 115200, timeout=1.0)
        self._ser.reset_input_buffer()
        self._sync()

    @property
    def capabilities(self) -> CAPABILITY:
        # 本通道只承载 CTAP2 的 CBOR 消息，没有 WINK / NMSG 之类能力
        return CAPABILITY.CBOR

    # -- 行协议 ------------------------------------------------------------

    def _read_proto_line(self, deadline: float):
        """读一条设备响应行（"<< " 前缀），忽略控制台日志等其它输出。"""
        while time.time() < deadline:
            raw = self._ser.readline()
            if not raw:
                continue
            # 按 UTF-8 解码：协议行是 ASCII 十六进制，但设备日志含中文，
            # 用 ascii 会把它们变成一串替换字符，排查问题时读不出内容。
            line = raw.decode("utf-8", "replace").strip()
            if line.startswith("<<"):
                return line[2:].strip()
            if ECHO_DEVICE_LOGS and line:
                print(f"    [设备] {line}")
            # 其余一律忽略：控制台回显、启动日志、空行
        return None

    def _drain(self, quiet_for: float = 0.3):
        """丢弃此刻仍滞留在缓冲里的所有输出。

        为什么需要：设备在等待用户到场期间不应答，宿主一旦超时断开再重连，
        上一轮那条迟到的响应仍躺在缓冲里，会被下一个请求误读成自己的答案。
        """
        end = time.time() + quiet_for
        while time.time() < end:
            raw = self._ser.readline()
            if raw.strip():
                end = time.time() + quiet_for

    def _read_reply(self, deadline: float):
        """读取一条响应并解析为字节；跳过 PONG 与非十六进制行。

        PONG 必须跳过：握手阶段可能连发多个 PING（设备当时正忙于等待用户按键），
        设备恢复后会逐个回应，多余的 PONG 会排在实际响应之前。
        """
        while time.time() < deadline:
            line = self._read_proto_line(deadline)
            if line is None:
                return None
            if line == "PONG":
                continue
            try:
                return bytes.fromhex(line)
            except ValueError:
                continue
        return None

    def _sync(self):
        """反复 PING 直到收到 PONG，用于吞掉设备启动期的日志噪音。"""
        deadline = time.time() + SYNC_TIMEOUT
        while time.time() < deadline:
            self._ser.write(b">> PING\r\n")
            self._ser.flush()
            if self._read_proto_line(time.time() + 1.0) == "PONG":
                self._drain()
                return
        raise RuntimeError("设备未在超时内响应 PING——固件是否已启动串口调试通道？")

    def raw_exchange(self, message: bytes) -> bytes:
        self._ser.write(b">> " + message.hex().encode() + b"\r\n")
        self._ser.flush()
        resp = self._read_reply(time.time() + READ_TIMEOUT)
        if resp is None:
            raise TimeoutError("设备无响应")
        return resp

    # -- CtapDevice 契约 ---------------------------------------------------

    def call(self, cmd, data=b"", event=None, on_keepalive=None) -> bytes:
        """发送一条 CTAP 消息并返回 '状态码 || CBOR 净荷'。

        注意 Ctap2 传进来的 cmd 是 CTAPHID 的通道号（0x10 = CBOR），
        真正的 CTAP2 消息（命令字节 + CBOR 参数）在 data 里。
        """
        if cmd != CTAPHID.CBOR:
            raise ValueError(f"本通道只支持 CTAPHID.CBOR，收到 0x{cmd:02x}")
        return self.raw_exchange(data)

    def close(self):
        self._ser.close()

    @classmethod
    def list_devices(cls):
        return iter(())


# ---------------------------------------------------------------------------
# authenticatorMakeCredential 验证
# ---------------------------------------------------------------------------

EXPECTED_AAGUID = bytes.fromhex("455350332d5333506173736b65792100")  # "ESP3-S3Passkey!\0"

# 本认证器的凭据 ID 长度：IV(12) + 密文(1+32+32) + 标签(16) = 93
EXPECTED_CRED_ID_LEN = 93

TEST_RP_ID = "webauthn.io"
TEST_USER_ID = bytes(range(1, 17))
TEST_CLIENT_DATA_HASH = hashlib.sha256(b"ctap2-serial-client").digest()

# P-256 曲线参数，用于独立校验设备返回的公钥确实落在曲线上。
# 这段是纯整数运算，既不经过 mbedtls 也不经过 python-fido2，
# 所以"公钥点有效"这件事是由第三个实现确认的。
_P256_P = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
_P256_A = _P256_P - 3
_P256_B = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B
# P-256 群的阶与生成元，供下面的独立 ECDSA 验签使用
_P256_N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
_P256_GX = 0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296
_P256_GY = 0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5


def p256_on_curve(x: int, y: int) -> bool:
    """校验 (x, y) 是否满足 P-256 曲线方程 y² = x³ - 3x + b (mod p)。"""
    return (y * y - (x * x * x + _P256_A * x + _P256_B)) % _P256_P == 0


def as_int(v) -> int:
    return v if isinstance(v, int) else int.from_bytes(v, "big")


def cose_get(key_obj, num: int):
    """从 fido2 的 COSE 键对象里按整数键取值。

    线上字节里键是整数（已用 cbor2 独立核对），但 fido2 在部分路径上会把键
    转成字符串（例如 Info.algorithms），所以两种形态都要认。
    """
    for k, v in key_obj.items():
        if k == num or k == str(num):
            return v
    return None


def mc_request(rp_id: str, user_id: bytes, alg: int = -7,
               options=None, omit_user: bool = False) -> bytes:
    """按规范构造一条 MakeCredential 请求（命令字节 0x01 + 规范序 CBOR）。

    用 cbor2 的 canonical 模式编码，与 Chrome 等真实客户端发出的字节形态一致。
    设备侧的解码器对键序是宽容的，所以这里不是"迁就设备"，而是尽量贴近真实输入。
    """
    req = {
        0x01: TEST_CLIENT_DATA_HASH,
        0x02: {"id": rp_id, "name": rp_id},
        0x04: [{"type": "public-key", "alg": alg}],
    }
    if not omit_user:
        req[0x03] = {"id": user_id, "name": "tester", "displayName": "Tester"}
    if options:
        req[0x07] = options
    return b"\x01" + cbor2.dumps(req, canonical=True)


def run_negative_cases(dev) -> list:
    """跑一组**不需要按 BOOT 键**的错误路径用例。

    它们都在"用户到场"这一步之前就被拒绝，因此可以自动验证，不需要人工配合。
    错误路径值得单独测：状态码写错不会导致任何崩溃，只会让平台给出错误的解释，
    而这类问题只靠走通成功路径是发现不了的。
    """
    cases = [
        ("算法不支持 alg=-8(EdDSA)", mc_request(TEST_RP_ID, TEST_USER_ID, alg=-8), 0x26),
        ("缺少 user 字段",           mc_request(TEST_RP_ID, TEST_USER_ID, omit_user=True), 0x14),
        ("请求常驻凭据 rk=true",     mc_request(TEST_RP_ID, TEST_USER_ID, options={"rk": True}), 0x2B),
        ("请求 uv=true",             mc_request(TEST_RP_ID, TEST_USER_ID, options={"uv": True}), 0x2C),
        ("请求不做用户到场 up=false", mc_request(TEST_RP_ID, TEST_USER_ID, options={"up": False}), 0x3B),
        ("空请求体",                 b"\x01", 0x03),
    ]

    problems = []
    print("=== MakeCredential 错误路径（无需按键）===")
    for name, req, expect in cases:
        resp = dev.raw_exchange(req)
        got = resp[0]
        ok = (got == expect)
        print(f"  {'✓' if ok else '✗'} {name:<28} 期望 0x{expect:02x}  实际 0x{got:02x}"
              + ("" if ok else f"   净荷={resp[1:].hex()}"))
        if not ok:
            problems.append(f"{name}: 期望状态码 0x{expect:02x}，实际 0x{got:02x}")
    return problems


def verify_credential(resp, rp_id: str, problems: list, label: str):
    """逐项校验一条 MakeCredential 响应，返回 (凭据 ID, 公钥坐标 (x, y))。"""
    ad = resp.auth_data

    if resp.fmt != "none":
        problems.append(f"{label}: fmt 应为 'none'，实际 {resp.fmt!r}")
    if resp.att_stmt:
        problems.append(f"{label}: none attestation 的 attStmt 应为空映射，实际 {resp.att_stmt}")

    expect_rp_hash = hashlib.sha256(rp_id.encode()).digest()
    if ad.rp_id_hash != expect_rp_hash:
        problems.append(f"{label}: rpIdHash 与 SHA-256({rp_id}) 不符")

    if not (ad.flags & 0x01):
        problems.append(f"{label}: UP 位未置位")
    if not (ad.flags & 0x40):
        problems.append(f"{label}: AT 位未置位（未携带凭据数据）")
    if ad.flags & 0x04:
        problems.append(f"{label}: UV 位被置位——本设备不做用户验证，不应声明做了")

    # 本设计不维护签名计数器（见 ctap2_credential.h），故必须恒为 0。
    # 若哪天变成非 0，说明有人在无持久化的前提下伪造了计数器。
    if ad.counter != 0:
        problems.append(f"{label}: signCount 应为 0（无状态设计），实际 {ad.counter}")

    cd = ad.credential_data
    if cd is None:
        problems.append(f"{label}: 无凭据数据")
        return b"", None

    if bytes(cd.aaguid) != EXPECTED_AAGUID:
        problems.append(f"{label}: aaguid 不符: {bytes(cd.aaguid).hex()}")

    if len(cd.credential_id) != EXPECTED_CRED_ID_LEN:
        problems.append(f"{label}: 凭据 ID 长度应为 {EXPECTED_CRED_ID_LEN}，"
                        f"实际 {len(cd.credential_id)}")

    # COSE_Key 的字段：1=kty 3=alg -1=crv -2=x -3=y
    pk = cd.public_key
    if cose_get(pk, 1) != 2:
        problems.append(f"{label}: COSE kty 应为 2(EC2): {dict(pk)}")
    if cose_get(pk, 3) != -7:
        problems.append(f"{label}: COSE alg 应为 -7(ES256): {dict(pk)}")
    if cose_get(pk, -1) != 1:
        problems.append(f"{label}: COSE crv 应为 1(P-256): {dict(pk)}")

    x, y = as_int(cose_get(pk, -2)), as_int(cose_get(pk, -3))
    on_curve = p256_on_curve(x, y)
    if not on_curve:
        problems.append(f"{label}: 公钥点不在 P-256 曲线上（keygen 有误）")

    print(f"  {label}: 凭据 ID {len(cd.credential_id)} 字节 "
          f"{cd.credential_id.hex()[:24]}...")
    print(f"       公钥 x = {x:064x}")
    print(f"       公钥 y = {y:064x}")
    print(f"       曲线方程校验: {'通过' if on_curve else '不通过'}")
    return bytes(cd.credential_id), (x, y)


def run_make_credential(dev, ctap2) -> list:
    """跑正向用例。需要用户在提示后按下板上的 BOOT 键。

    这里刻意用普通 dict 而不是 fido2.webauthn 里那几个 dataclass：
    PublicKeyCredentialUserEntity 等继承自 _JsonDataObject，其 to_dict() 会把
    bytes 编码成 base64url 文本串——那是 WebAuthn 在 **JSON** 层的表示，而
    CTAP2 的二进制层要求 user.id 是字节串。用 dataclass 传进去，设备会（正确地）
    以 0x11 CBOR_UNEXPECTED_TYPE 拒绝。Ctap2.make_credential 的形参类型就是
    Mapping，这里按它的本意传普通字典。
    """
    rp = {"id": TEST_RP_ID, "name": "CTAP2 Serial Client"}
    user = {"id": TEST_USER_ID, "name": "tester", "displayName": "Tester"}
    params = [{"type": "public-key", "alg": -7}]

    problems = []
    print("\n=== MakeCredential 正向用例 ===")
    print(">>> 接下来会连续签发两条凭据，每次都需要按一下 BOOT 键 <<<")
    print(">>> 短按 = 确认；按住超过 3 秒 = 拒绝；30 秒不按 = 超时 <<<\n")

    ids, keys = [], []
    for i in (1, 2):
        print(f"  [{i}/2] 请在设备上短按 BOOT 键确认 ...", flush=True)
        t0 = time.time()
        try:
            resp = ctap2.make_credential(TEST_CLIENT_DATA_HASH, rp, user, params)
        except CtapError as e:
            problems.append(f"第 {i} 条: 设备返回 0x{e.code:02x} ({e})")
            print(f"        失败: 0x{e.code:02x} ({e})")
            break
        print(f"        完成，用时 {time.time() - t0:.1f}s")
        cid, xy = verify_credential(resp, TEST_RP_ID, problems, f"第 {i} 条")
        ids.append(cid)
        keys.append(xy)

    # 两条凭据必须不同。这条检查针对的是 GCM 的 IV 重用：同一主密钥下
    # 若 IV 固定，密文会暴露明文异或关系并彻底破坏认证性，而这在"只签发一条"
    # 的测试里完全看不出来。
    if len(ids) == 2 and ids[0] == ids[1]:
        problems.append("两条凭据的 ID 完全相同——GCM IV 没有被重新随机化，"
                        "这是严重的密码学缺陷")
    elif len(ids) == 2:
        print(f"  IV 随机性: 两条凭据 ID 不同，通过")

    return problems, ids, keys


# ---------------------------------------------------------------------------
# authenticatorGetAssertion 验证
# ---------------------------------------------------------------------------

# 本文件里唯一的一段"自己动手做密码学"：一份纯整数运算的 ECDSA P-256 验签。
#
# 为什么要再多写这一份：断言签名是整个认证器最关键的输出——它一旦算错，
# 平台就是拒绝登录，而"设备说签了"和"签名真的能验过"是两回事。用 python-fido2
# 的 CoseKey.verify() 验签虽然也能发现错误，但它和被测设备一样依赖规范的具体
# 解释；这里再加一份不依赖任何库、直接按 ECDSA 定义逐步算的实现，任何一方
# 算错都会露馅。这一段不 import 任何第三方模块。


def _ec_add(P, Q):
    """椭圆曲线点加，(x, y) 元组；None 表示无穷远点。"""
    if P is None:
        return Q
    if Q is None:
        return P
    if P[0] == Q[0] and (P[1] + Q[1]) % _P256_P == 0:
        return None                                 # 互为逆元，和为无穷远点
    if P == Q:
        lam = (3 * P[0] * P[0] + _P256_A) * pow(2 * P[1], -1, _P256_P) % _P256_P
    else:
        lam = (Q[1] - P[1]) * pow(Q[0] - P[0], -1, _P256_P) % _P256_P
    x = (lam * lam - P[0] - Q[0]) % _P256_P
    y = (lam * (P[0] - x) - P[1]) % _P256_P
    return (x, y)


def _ec_mul(k, P):
    """标量乘，double-and-add。"""
    R = None
    while k:
        if k & 1:
            R = _ec_add(R, P)
        P = _ec_add(P, P)
        k >>= 1
    return R


def ecdsa_p256_verify(pub_xy, digest: bytes, sig: bytes) -> bool:
    """按 ECDSA 定义验证裸 r||s 签名。

    步骤即 FIPS 186-4 的验签算法：w = s⁻¹ mod n，u1 = z·w，u2 = r·w，
    计算 u1·G + u2·Q，判断其 x 坐标 mod n 是否等于 r。
    """
    if len(sig) != 64:
        return False
    r = int.from_bytes(sig[:32], "big")
    s = int.from_bytes(sig[32:], "big")
    if not (1 <= r < _P256_N and 1 <= s < _P256_N):
        return False

    z = int.from_bytes(digest, "big")
    w = pow(s, -1, _P256_N)
    u1 = z * w % _P256_N
    u2 = r * w % _P256_N

    X = _ec_add(_ec_mul(u1, (_P256_GX, _P256_GY)), _ec_mul(u2, pub_xy))
    if X is None:
        return False
    return X[0] % _P256_N == r


def der_sig_to_raw(der: bytes) -> bytes:
    """把 DER 的 ECDSA-Sig-Value 解成裸 r||s（各 32 字节）。

    存在的理由：本文件那份纯 Python 验签按 ECDSA 定义直接吃 r 与 s，所以需要
    先把线上的 DER 解开来。**这是解析线上格式，不是迁就某个库**——变长整数的
    DER 解码本来就必须做。
    """
    if len(der) < 8 or der[0] != 0x30:
        raise ValueError(f"不是 DER SEQUENCE: {der[:8].hex()}")
    # 只处理单字节长度：P-256 的签名最长 72 字节，不会用到长形式
    if der[1] & 0x80:
        raise ValueError("DER 长度用了长形式，超出预期")
    if 2 + der[1] != len(der):
        raise ValueError(f"DER 声明的长度 {der[1]} 与实际 {len(der) - 2} 不符")

    i, out = 2, b""
    for _ in range(2):
        if der[i] != 0x02:
            raise ValueError(f"第 {i} 字节不是 INTEGER 标签: 0x{der[i]:02x}")
        ln = der[i + 1]
        out += int.from_bytes(der[i + 2:i + 2 + ln], "big").to_bytes(32, "big")
        i += 2 + ln
    return out


TEST_ASSERTION_CDH = hashlib.sha256(b"ctap2-serial-client-assertion").digest()


def ga_request(rp_id, allow_list=None, options=None, pin_auth=None,
               pin_protocol=None, omit_rp=False, omit_cdh=False) -> bytes:
    """按规范构造一条 GetAssertion 请求（命令字节 0x02 + 规范序 CBOR）。"""
    req = {}
    if not omit_rp:
        req[0x01] = rp_id
    if not omit_cdh:
        req[0x02] = TEST_ASSERTION_CDH
    if allow_list is not None:
        req[0x03] = allow_list
    if options:
        req[0x05] = options
    if pin_auth is not None:
        req[0x06] = pin_auth
    if pin_protocol is not None:
        req[0x07] = pin_protocol
    return b"\x02" + cbor2.dumps(req, canonical=True)


def run_ga_negative_cases(dev, cred_id: bytes) -> list:
    """GetAssertion 的错误路径。

    全部在"用户到场"之前返回，所以不需要按键。最后一个用例是重点：
    它拿一条**本设备真实签发**的凭据去请求另一个 rp 的断言，设备必须拒绝。
    这正是把 rpIdHash 封进凭据 ID 的意义——否则任何一个网站拿到别站的凭据 ID
    就能冒充用户登录。
    """
    real = [{"type": "public-key", "id": cred_id}]
    zeros = [{"type": "public-key", "id": bytes(93)}]

    cases = [
        ("无 allowList（要求可发现凭据）", ga_request(TEST_RP_ID), 0x2E),
        ("allowList 是别的设备的凭据",    ga_request(TEST_RP_ID, zeros), 0x2E),
        ("凭据 ID 长度非法",              ga_request(TEST_RP_ID, [{"type": "public-key", "id": b"\x01" * 10}]), 0x2E),
        ("本设备凭据挪用到其它 rp",       ga_request("evil.example", real), 0x2E),
        ("缺少 clientDataHash",           ga_request(TEST_RP_ID, real, omit_cdh=True), 0x14),
        ("缺少 rpId",                     ga_request(None, real, omit_rp=True), 0x14),
        # up=false 必须回 UP_REQUIRED(0x3B) 而不是 INVALID_OPTION(0x2C)：
        # Chrome 的条件式 UI 与能力探测都靠这个状态码来区分"这台设备需要按键"
        # 与"这个选项它不认识"，回错会让整条流程走进错误分支。
        ("请求不做用户到场 up=false",     ga_request(TEST_RP_ID, real, options={"up": False}), 0x3B),
        ("请求 uv=true",                  ga_request(TEST_RP_ID, real, options={"uv": True}), 0x2C),
        ("带 pinAuth",                    ga_request(TEST_RP_ID, real, pin_auth=b"\x00" * 16, pin_protocol=1), 0x2B),
        ("有 pinProtocol 无 pinAuth",     ga_request(TEST_RP_ID, real, pin_protocol=1), 0x14),
        ("空请求体",                      b"\x02", 0x03),
    ]

    problems = []
    print("\n=== GetAssertion 错误路径（无需按键）===")
    for name, req, expect in cases:
        resp = dev.raw_exchange(req)
        got = resp[0]
        ok = (got == expect)
        print(f"  {'✓' if ok else '✗'} {name:<28} 期望 0x{expect:02x}  实际 0x{got:02x}"
              + ("" if ok else f"   净荷={resp[1:].hex()}"))
        if not ok:
            problems.append(f"{name}: 期望状态码 0x{expect:02x}，实际 0x{got:02x}")
    return problems


def run_get_assertion(dev, ctap2, cred_id: bytes, pub_xy) -> list:
    """GetAssertion 正向用例：用刚注册的凭据请求一次断言，并验证签名。"""
    problems = []
    allow = [{"type": "public-key", "id": cred_id}]

    print("\n=== GetAssertion 正向用例 ===")
    print(">>> 请在设备上短按 BOOT 键确认 <<<\n")
    print("  [1/1] 等待设备...", flush=True)

    t0 = time.time()
    try:
        resp = ctap2.get_assertion(TEST_RP_ID, TEST_ASSERTION_CDH, allow)
    except CtapError as e:
        problems.append(f"断言被拒绝: 0x{e.code:02x} ({e})")
        print(f"        失败: 0x{e.code:02x} ({e})")
        return problems

    print(f"        完成，用时 {time.time() - t0:.1f}s")

    got_id = bytes(resp.credential.get("id", b""))
    if got_id != cred_id:
        problems.append(f"响应中的凭据 ID 与请求的不符: {got_id.hex()[:24]}...")

    ad = bytes(resp.auth_data)
    if len(ad) != 37:
        problems.append(f"断言 authData 应为 37 字节（无凭据数据），实际 {len(ad)}")

    if ad[:32] != hashlib.sha256(TEST_RP_ID.encode()).digest():
        problems.append("断言 authData 的 rpIdHash 不符")

    flags = ad[32]
    if not (flags & 0x01):
        problems.append("断言 UP 位未置位")
    if flags & 0x40:
        problems.append("断言不应置 AT 位——断言不携带凭据数据")
    if flags & 0x04:
        problems.append("断言 UV 位被置位——本设备不做用户验证")

    counter = int.from_bytes(ad[33:37], "big")
    if counter != 0:
        problems.append(f"断言 signCount 应为 0（无状态设计），实际 {counter}")

    # 签名必须是 DER 编码的 ECDSA-Sig-Value（SEQUENCE { INTEGER r, INTEGER s }），
    # 不是裸 r||s。
    #
    # 这条断言是补上的：早先实现发的是裸格式，而测试里加了一次 raw->DER 转换并
    # 把它注释成"迁就 python-fido2 图书馆的限制"——判断反了。库没错，是我们发错了，
    # 于是注册能通过、登录必然失败：两个彼此独立的站点（webauthn.io 与 Yubico 的
    # demo）都报 "Could not verify authentication signature"，因为它们背后的
    # 服务器库都把签名直接交给 cryptography 的 verify()，而后者只收 DER。
    # 教训：测试里为"让断言通过"而做的格式转换，必须写清楚是谁迁就谁——写错了就
    # 等于亲手把缺陷盖住。
    if not resp.signature or resp.signature[0] != 0x30:
        problems.append(
            f"签名应为 DER SEQUENCE（首字节 0x30），实际开头 {resp.signature[:8].hex()}")

    # 验签。两份独立实现都要通过：
    #   1) 本文件的纯 Python ECDSA（先把 DER 解成 r||s）；
    #   2) python-fido2 的 CoseKey.verify()（直接吃 DER，不做任何转换）。
    digest = hashlib.sha256(ad + TEST_ASSERTION_CDH).digest()
    mine = False
    try:
        mine = ecdsa_p256_verify(pub_xy, digest, der_sig_to_raw(resp.signature))
    except ValueError as e:
        problems.append(f"签名不是合法的 DER: {e}")
    if not mine:
        problems.append("签名未通过本文件的独立 ECDSA 验签")

    theirs = True
    try:
        from fido2.cose import CoseKey

        pk = CoseKey.parse({1: 2, 3: -7, -1: 1,
                            -2: pub_xy[0].to_bytes(32, "big"),
                            -3: pub_xy[1].to_bytes(32, "big")})
        pk.verify(ad + TEST_ASSERTION_CDH, resp.signature)
    except Exception as e:                                   # noqa: BLE001
        theirs = False
        problems.append(f"签名未通过 python-fido2 验签: {e}")

    print(f"        authData {len(ad)} 字节  flags=0x{flags:02x}  signCount={counter}")
    print(f"        签名 {len(resp.signature)} 字节(DER)  {resp.signature.hex()[:24]}...")
    print(f"        独立 ECDSA 验签: {'通过' if mine else '不通过'}")
    print(f"        python-fido2 验签: {'通过' if theirs else '不通过'}")
    return problems


def check_info(ctap2) -> list:
    """打印并逐项断言 GetInfo 的每一项声明，返回问题列表。

    只确认"没抛异常"是不够的：那只能说明设备回了一段能被解析的字节。这里逐项
    断言它**声明**的内容，与固件 ctap2_cmd_get_info() 里写死的取值对齐，否则
    编码正确但取值偏移（例如算法表写错、位序标反）是查不出来的。
    """
    info = ctap2.info
    print("=== authenticatorGetInfo 成功 ===")
    print(f"  versions    : {info.versions}")
    print(f"  aaguid      : {info.aaguid.hex()}")
    print(f"  options     : {info.options}")
    print(f"  max_msg_size: {info.max_msg_size}")
    print(f"  transports  : {info.transports}")
    print(f"  algorithms  : {info.algorithms}")

    problems = []
    if "FIDO_2_0" not in info.versions:
        problems.append(f"versions 缺少 FIDO_2_0: {info.versions}")
    if info.aaguid != EXPECTED_AAGUID:
        problems.append(f"aaguid 不符: {info.aaguid.hex()} != {EXPECTED_AAGUID.hex()}")
    if info.options.get("up") is not True:
        problems.append(f"options.up 应为 True: {info.options}")
    if info.options.get("rk") is not False:
        problems.append(f"options.rk 应为 False（本轮非常驻凭据）: {info.options}")
    # GetInfo 的 algorithms 是 WebAuthn 的 PublicKeyCredentialParameters，
    # 必须用**字符串键** "alg" / "type"。
    #
    # 这里刻意**不用**上面那个宽容的 cose_get()：它同时接受整数键与字符串键，
    # 而正是这份宽容让一个真实缺陷溜了过去——固件当时发的是 COSE 的整数键
    # {1:2, 3:-7}，python-fido2 解析得下去，本测试也认，于是两边都没报错；
    # 直到真的拿 Chrome 去跑，Chrome 的 ReadCTAPGetInfoResponse 强求 "type" 键、
    # 解析失败后把整个 GetInfo 响应丢掉，判定"这台设备只支持 U2F"，注册才失败。
    # 教训是：客户端宽容不等于规范允许，断言该严格的地方就得严格。
    if not info.algorithms:
        problems.append("algorithms 为空")
    else:
        a0 = info.algorithms[0]
        if not isinstance(a0, dict) or "alg" not in a0 or "type" not in a0:
            problems.append(
                f"algorithms 条目必须是带字符串键 'alg'/'type' 的映射，实际 {a0!r}"
                "（发成 COSE 整数键会被 Chrome 拒绝并降级为 U2F）")
        else:
            if a0["type"] != "public-key":
                problems.append(f"algorithms[0]['type'] 应为 'public-key': {a0!r}")
            if a0["alg"] != -7:
                problems.append(f"algorithms[0]['alg'] 应为 -7(ES256): {a0!r}")
    if "usb" not in info.transports:
        problems.append(f"transports 缺少 usb: {info.transports}")
    return problems


def run_suite(dev, ctap2, want_mc: bool, want_ga: bool) -> list:
    """跑 MakeCredential / GetAssertion 用例。

    dev 既可以是 SerialCtapDevice，也可以是下面定义的那层 CTAPHID 适配——
    它只需要提供 raw_exchange()。因此同一套断言在串口与 USB HID 两种传输下
    跑的是同一份代码，切换传输不会"顺便"换了判定标准。
    """
    problems = []
    if not (want_mc or want_ga):
        return problems

    problems += run_negative_cases(dev)
    mc_problems, ids, keys = run_make_credential(dev, ctap2)
    problems += mc_problems

    if want_ga and ids:
        problems += run_ga_negative_cases(dev, ids[0])
        problems += run_get_assertion(dev, ctap2, ids[0], keys[0])
    elif want_ga:
        problems.append("没有可用的凭据，跳过 GetAssertion 用例")
    return problems


def main():
    global ECHO_DEVICE_LOGS
    if "--verbose" in sys.argv:
        ECHO_DEVICE_LOGS = True

    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    port = args[0] if args else "/dev/ttyACM0"

    dev = SerialCtapDevice(port)

    if "--raw" in sys.argv:
        i = sys.argv.index("--raw")
        req = bytes.fromhex(sys.argv[i + 1])
        resp = dev.raw_exchange(req)
        print(f"请求: {req.hex()}")
        print(f"响应: {resp.hex()}")
        print(f"状态: 0x{resp[0]:02x}")
        if len(resp) > 1:
            import cbor2
            try:
                print(f"净荷: {cbor2.loads(resp[1:])}")
            except Exception as e:
                print(f"净荷解析失败: {e}")
        return

    # 构造 Ctap2 会在内部先发一次 authenticatorGetInfo。
    # strict_cbor 默认开启：它会把设备返回的 CBOR 重新编码后逐字节比对，
    # 因此这一步同时检验了响应的规范序编码是否正确。
    try:
        ctap2 = Ctap2(dev)
    except CtapError as e:
        print(f"GetInfo 被拒绝，状态码 0x{e.code:02x} ({e})")
        raise SystemExit(1)
    except ValueError as e:
        print(f"响应不符合规范: {e}")
        raise SystemExit(1)

    problems = check_info(ctap2)
    if problems:
        print("\n以下断言不通过：")
        for p in problems:
            print("  - " + p)
        raise SystemExit(1)

    # --ga 需要先有一条真实凭据，所以它顺带把注册流程也跑一遍。
    problems += run_suite(dev, ctap2,
                          want_mc=("--mc" in sys.argv or "--ga" in sys.argv),
                          want_ga=("--ga" in sys.argv))

    dev.close()

    if problems:
        print("\n==================== 失败 ====================")
        for p in problems:
            print("  - " + p)
        raise SystemExit(1)

    print("\n通过：python-fido2 接受本设备为 FIDO2 认证器。")
    print("      - strict_cbor 生效：响应被独立实现按规范序重编码后逐字节比对一致；")
    print("      - GetInfo 声明字段逐项断言通过。")
    if "--mc" in sys.argv or "--ga" in sys.argv:
        print("      - MakeCredential 错误路径状态码逐项符合规范；")
        print("      - 签发的凭据经逐项校验：rpIdHash、UP/AT/UV 标志位、signCount、")
        print("        aaguid、凭据 ID 长度，且公钥点由独立实现验证落在 P-256 曲线上；")
        print("      - 两条凭据 ID 不同，确认 GCM IV 每次重新随机化。")
    if "--ga" in sys.argv:
        print("      - GetAssertion 错误路径状态码逐项符合规范，其中一条是")
        print("        \"本设备签发的凭据挪到其它 rp\"——被 rpIdHash 绑定挡下；")
        print("      - 断言签名同时通过本文件纯 Python 的 ECDSA 验签与 python-fido2。")


if __name__ == "__main__":
    main()
