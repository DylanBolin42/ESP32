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

import sys
import time

import serial
from fido2.ctap import CtapDevice, CtapError
from fido2.ctap2 import Ctap2
from fido2.hid import CAPABILITY, CTAPHID

SYNC_TIMEOUT = 15.0
READ_TIMEOUT = 10.0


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
        while time.time() < deadline:
            raw = self._ser.readline()
            if not raw:
                continue
            line = raw.decode("ascii", "replace").strip()
            if line.startswith("<<"):
                return line[2:].strip()
            # 其余一律忽略：控制台回显、启动日志、空行
        return None

    def _sync(self):
        """反复 PING 直到收到 PONG，用于吞掉设备启动期的日志噪音。"""
        deadline = time.time() + SYNC_TIMEOUT
        while time.time() < deadline:
            self._ser.write(b">> PING\r\n")
            self._ser.flush()
            if self._read_proto_line(time.time() + 1.0) == "PONG":
                return
        raise RuntimeError("设备未在超时内响应 PING——固件是否已启动串口调试通道？")

    def raw_exchange(self, message: bytes) -> bytes:
        self._ser.write(b">> " + message.hex().encode() + b"\r\n")
        self._ser.flush()
        line = self._read_proto_line(time.time() + READ_TIMEOUT)
        if line is None:
            raise TimeoutError("设备无响应")
        return bytes.fromhex(line)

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


def main():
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
    def cose_field(entry, key: int):
        """取 COSE 条目里某个整数键的值。

        线上字节里键是整数（已用 cbor2 独立核对过），但 fido2 的 Info 解析会把
        这类 dict 的键统一转成字符串，所以两种形态都要认。
        """
        for k, v in entry.items():
            if k == key or k == str(key):
                return v
        return None

    EXPECTED_AAGUID = bytes.fromhex("455350332d5333506173736b65792100")  # "ESP3-S3Passkey!\0"
    problems = []
    if "FIDO_2_0" not in info.versions:
        problems.append(f"versions 缺少 FIDO_2_0: {info.versions}")
    if info.aaguid != EXPECTED_AAGUID:
        problems.append(f"aaguid 不符: {info.aaguid.hex()} != {EXPECTED_AAGUID.hex()}")
    if info.options.get("up") is not True:
        problems.append(f"options.up 应为 True: {info.options}")
    if info.options.get("rk") is not False:
        problems.append(f"options.rk 应为 False（本轮非常驻凭据）: {info.options}")
    es256 = [a for a in info.algorithms if cose_field(a, 3) == -7]
    if not es256:
        problems.append(f"algorithms 中未见 ES256(COSE alg -7): {info.algorithms}")
    elif cose_field(es256[0], 1) != 2:
        problems.append(f"ES256 条目的 kty 应为 2(EC2): {es256[0]}")
    if "usb" not in info.transports:
        problems.append(f"transports 缺少 usb: {info.transports}")

    if problems:
        print("\n以下断言不通过：")
        for p in problems:
            print("  - " + p)
        raise SystemExit(1)

    dev.close()
    print("\n通过：python-fido2 接受本设备为 FIDO2 认证器。")
    print("      - strict_cbor 生效：响应被独立实现按规范序重编码后逐字节比对一致；")
    print("      - 上列声明字段逐项断言通过。")


if __name__ == "__main__":
    main()
