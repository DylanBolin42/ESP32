#!/usr/bin/env python3
"""
通过真正的 USB CTAPHID 驱动设备上的 CTAP2 核心。

与 ctap2_serial_client.py 的关系：那份走的是开发期的串口行协议，这份走的是
浏览器用的同一条路——USB HID 上的 CTAPHID（分包、通道号、保活全都真的走一遍）。
两者复用同一套断言与同一个客户端库（python-fido2），所以"切到 USB 之后协议
行为有没有变"不靠人比对输出，而是同一份判定标准跑在两种传输上。

用法:
    ctaphid_client.py            列出设备，并取回自上次读取以来的设备日志
    ctaphid_client.py --log      只取设备日志（不跑 CTAP2 用例）
    ctaphid_client.py --mc       加跑 MakeCredential（需按 2 次 BOOT 键）
    ctaphid_client.py --ga       加跑 GetAssertion（含 --mc，共按 3 次键）

设备日志为什么在这里：切到 USB HID 之后串口控制台就没了（ESP32-S3 只有一个
USB PHY）。固件把 esp_log 的输出同时留在内存环形缓冲里，主机用厂商自定义命令
0x40 取回——0x40 起是规范留给厂商的区段，浏览器不会使用它。
"""

import os
import sys
import time

from fido2.ctap import CtapError
from fido2.ctap2 import Ctap2
from fido2.hid import CTAPHID, CtapHidDevice

# 与 components/hal_layer/usb_hal.c 里的 USB_VID / USB_PID 一致
OUR_VID = 0x303A
OUR_PID = 0x4A01

# 厂商自定义的取日志命令，与 components/ctap2/include/ctap2/ctaphid.h 一致
CTAPHID_CMD_VENDOR_LOG = 0x40

# 日志一次最多取这么多轮，防止设备端异常时在这里死循环
LOG_MAX_ROUNDS = 64


class HidCtapDevice:
    """把 CtapHidDevice 适配成 ctap2_serial_client 里断言代码期望的形状。

    那套断言只用到 raw_exchange()——"发一条 CTAP2 消息，拿回状态码+净荷"。
    两种传输在这一层的语义完全一致，所以这里只需要一行转发，断言代码一个字
    都不用改。
    """

    def __init__(self, dev: CtapHidDevice):
        self._dev = dev

    def raw_exchange(self, message: bytes) -> bytes:
        return self._dev.call(CTAPHID.CBOR, message)


def find_device() -> CtapHidDevice:
    """按 VID/PID 找到本设备。

    不取列表里的第一台：机器上可能还插着别的 FIDO 密钥（甚至手机模拟的），
    拿错了会去测别人的设备，而结果看起来还挺正常。
    """
    found = []
    for dev in CtapHidDevice.list_devices():
        desc = dev.descriptor
        if desc.vid == OUR_VID and desc.pid == OUR_PID:
            found.append(dev)

    if not found:
        return None
    if len(found) > 1:
        print(f"注意：找到 {len(found)} 台 VID:PID = {OUR_VID:04x}:{OUR_PID:04x} 的设备，"
              f"使用第一台")
    return found[0]


def fetch_logs(dev: CtapHidDevice) -> bytes:
    """反复取设备日志直到设备回空。

    设备侧是"读取即消费"的语义，所以循环几次就能把累积的日志全部拿到；
    一轮取空即代表当前没有更多了。
    """
    out = b""
    for _ in range(LOG_MAX_ROUNDS):
        chunk = dev.call(CTAPHID_CMD_VENDOR_LOG, b"")
        if not chunk:
            break
        out += chunk
    return out


def main():
    # 复用串口那份里的断言与用例。放在这里 import 是为了让 --help 之类的
    # 快速失败路径不必先加载整套测试代码。
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    try:
        import ctap2_serial_client as sc
    except ImportError as e:
        print(f"无法导入 ctap2_serial_client（需要 pyserial/cbor2）: {e}")
        raise SystemExit(2)

    dev = find_device()
    if dev is None:
        print(f"未找到 VID:PID = {OUR_VID:04x}:{OUR_PID:04x} 的 USB 设备。")
        print("排查顺序：")
        print("  1. lsusb | grep 303a      —— 设备是否已被主机枚举")
        print("  2. 固件是否确实构建于 USB HID 模式（CONFIG_CTAP2_TRANSPORT_USB_HID）")
        print("  3. 设备是否停在启动早期就崩了（此时只能断电重上电再刷串口版固件）")
        raise SystemExit(1)

    # 能走到这里就已经说明很多事情：CtapHidDevice 的构造函数内部会发
    # CTAPHID_INIT 并校验 nonce 回送，通道号、协议版本、能力位都是从设备真实
    # 应答里解出来的。所以下面这几行不是"我们的日志"，是设备的自证。
    d = dev.descriptor
    print("=== 已连接 USB CTAPHID 设备 ===")
    print(f"  VID:PID     : {d.vid:04x}:{d.pid:04x}")
    print(f"  报文长度    : {d.report_size_in} in / {d.report_size_out} out")
    print(f"  CTAPHID 版本: {dev.version}")
    print(f"  设备版本    : {dev.device_version}")
    print(f"  能力位      : 0x{dev.capabilities:02x}"
          f"{'（CBOR）' if dev.capabilities & 0x04 else '（未声明 CBOR！）'}")

    if dev.capabilities & 0x04 == 0:
        print("设备未声明 CBOR 能力，浏览器不会把它当成 CTAP2 认证器。")
        raise SystemExit(1)

    # 先取设备日志：设备侧的启动过程与 INIT 处理都在里面，
    # 后面跑用例时如果出问题，这份日志就是现场证据。
    logs = fetch_logs(dev)
    if logs:
        print("\n--- 设备日志（自上次读取以来）---")
        for line in logs.decode("utf-8", "replace").splitlines():
            print("  | " + line)
    print()

    if "--log" in sys.argv:
        return

    # Ctap2 构造时会先发一次 authenticatorGetInfo
    try:
        ctap2 = Ctap2(dev)
    except CtapError as e:
        print(f"GetInfo 被拒绝，状态码 0x{e.code:02x} ({e})")
        raise SystemExit(1)
    except ValueError as e:
        print(f"响应不符合规范: {e}")
        raise SystemExit(1)

    problems = sc.check_info(ctap2)
    if problems:
        print("\n以下断言不通过：")
        for p in problems:
            print("  - " + p)
        raise SystemExit(1)

    problems += sc.run_suite(HidCtapDevice(dev), ctap2,
                             want_mc=("--mc" in sys.argv or "--ga" in sys.argv),
                             want_ga=("--ga" in sys.argv))

    if problems:
        print("\n==================== 失败 ====================")
        for p in problems:
            print("  - " + p)
        print("\n--- 设备日志 ---")
        for line in fetch_logs(dev).decode("utf-8", "replace").splitlines():
            print("  | " + line)
        raise SystemExit(1)

    print("\n通过：经真实 USB CTAPHID 链路，python-fido2 接受本设备为 FIDO2 认证器。")
    print("      - CTAPHID 通道分配、分包重组、保活全部走通；")
    print("      - 载荷与串口模式跑的是同一套断言。")


if __name__ == "__main__":
    main()
