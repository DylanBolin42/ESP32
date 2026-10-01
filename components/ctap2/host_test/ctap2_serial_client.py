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
    print(f"  versions    : {getattr(info, 'versions', None)}")
    print(f"  aaguid      : {getattr(info, 'aaguid', b'').hex()}")
    print(f"  options     : {getattr(info, 'options', None)}")
    print(f"  max_msg_size: {getattr(info, 'max_msg_size', None)}")
    ext = {k: v for k, v in info._fields.items()
           if k not in (1, 3, 4, 5)}
    print(f"  其余字段    : {ext}")

    dev.close()
    print("\n通过：python-fido2 已接受本设备为 FIDO2 认证器（严格规范序校验开启）")


if __name__ == "__main__":
    main()
