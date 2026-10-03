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


def verify_credential(resp, rp_id: str, problems: list, label: str) -> bytes:
    """逐项校验一条 MakeCredential 响应，返回其中的凭据 ID。"""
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
        return b""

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
    return bytes(cd.credential_id)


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

    ids = []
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
        ids.append(verify_credential(resp, TEST_RP_ID, problems, f"第 {i} 条"))

    # 两条凭据必须不同。这条检查针对的是 GCM 的 IV 重用：同一主密钥下
    # 若 IV 固定，密文会暴露明文异或关系并彻底破坏认证性，而这在"只签发一条"
    # 的测试里完全看不出来。
    if len(ids) == 2 and ids[0] == ids[1]:
        problems.append("两条凭据的 ID 完全相同——GCM IV 没有被重新随机化，"
                        "这是严重的密码学缺陷")
    elif len(ids) == 2:
        print(f"  IV 随机性: 两条凭据 ID 不同，通过")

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

    info = ctap2.info
    print("=== authenticatorGetInfo 成功 ===")
    print(f"  versions    : {info.versions}")
    print(f"  aaguid      : {info.aaguid.hex()}")
    print(f"  options     : {info.options}")
    print(f"  max_msg_size: {info.max_msg_size}")
    print(f"  transports  : {info.transports}")
    print(f"  algorithms  : {info.algorithms}")

    # 只确认"没抛异常"是不够的：那只能说明设备回了一段能被解析的字节。
    # 这里逐项断言它**声明**的内容，与固件 ctap2_cmd_get_info() 里写死的取值对齐，
    # 否则编码正确但取值偏移（例如算法表写错、位序标反）是查不出来的。
    problems = []
    if "FIDO_2_0" not in info.versions:
        problems.append(f"versions 缺少 FIDO_2_0: {info.versions}")
    if info.aaguid != EXPECTED_AAGUID:
        problems.append(f"aaguid 不符: {info.aaguid.hex()} != {EXPECTED_AAGUID.hex()}")
    if info.options.get("up") is not True:
        problems.append(f"options.up 应为 True: {info.options}")
    if info.options.get("rk") is not False:
        problems.append(f"options.rk 应为 False（本轮非常驻凭据）: {info.options}")
    es256 = [a for a in info.algorithms if cose_get(a, 3) == -7]
    if not es256:
        problems.append(f"algorithms 中未见 ES256(COSE alg -7): {info.algorithms}")
    elif cose_get(es256[0], 1) != 2:
        problems.append(f"ES256 条目的 kty 应为 2(EC2): {es256[0]}")
    if "usb" not in info.transports:
        problems.append(f"transports 缺少 usb: {info.transports}")

    if problems:
        print("\n以下断言不通过：")
        for p in problems:
            print("  - " + p)
        raise SystemExit(1)

    if "--mc" in sys.argv:
        problems += run_negative_cases(dev)
        problems += run_make_credential(dev, ctap2)

    dev.close()

    if problems:
        print("\n==================== 失败 ====================")
        for p in problems:
            print("  - " + p)
        raise SystemExit(1)

    print("\n通过：python-fido2 接受本设备为 FIDO2 认证器。")
    print("      - strict_cbor 生效：响应被独立实现按规范序重编码后逐字节比对一致；")
    print("      - GetInfo 声明字段逐项断言通过。")
    if "--mc" in sys.argv:
        print("      - MakeCredential 错误路径状态码逐项符合规范；")
        print("      - 签发的凭据经逐项校验：rpIdHash、UP/AT/UV 标志位、signCount、")
        print("        aaguid、凭据 ID 长度，且公钥点由独立实现验证落在 P-256 曲线上。")


if __name__ == "__main__":
    main()
