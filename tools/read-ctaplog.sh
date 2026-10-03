#!/usr/bin/env bash
#
# 把设备上的日志镜像分区读出来并打印。
#
# 用在什么时候：USB 没能枚举成功、设备既没有串口控制台又连不上 CTAPHID 的时刻。
# 那时应用可能还活着（心跳一直在写），只是不说话了——日志镜像就是为了这一刻。
#
# 前提：设备必须已经停在 ROM 下载模式（长按 PWR 6 秒关机 → 按住 BOOT →
# 点按 PWR 开机 → 松 BOOT），并且**不做任何复位**直接读，否则读到的会是
# 重启后的内容。
#
# 用法: tools/read-ctaplog.sh [串口]     默认 /dev/ttyACM0
set -euo pipefail

PORT="${1:-/dev/ttyACM0}"
OUT="$(mktemp -t ctaplog.XXXXXX.bin)"
trap 'rm -f "$OUT"' EXIT

# 偏移与大小取自 partitions.csv，改动那里时这里要同步
readonly CTA_LOG_OFFSET=0x110000
readonly CTA_LOG_SIZE=0x10000

# --before no_reset：设备已经在下载模式里了，再复位一次会把它弹出去，
# 而在这个主机上 RTS 复位只能进不能出（见 memory: esp32s3-usb-reset-and-recovery）。
python -m esptool --chip esp32s3 --port "$PORT" \
       --before no_reset --after no_reset \
       read_flash "$CTA_LOG_OFFSET" "$CTA_LOG_SIZE" "$OUT" >/dev/null

echo "=== 设备日志镜像（自本次上电以来）==="
python3 - "$OUT" <<'PY'
import sys
raw = open(sys.argv[1], "rb").read()
# 未写入的部分是擦除后的 0xFF，去掉它只留下真正写过的内容
raw = raw.rstrip(b"\xff")
if not raw.strip():
    print("(分区是空的——说明日志镜像任务从未跑起来，或者根本没走到那一步)")
else:
    sys.stdout.write(raw.decode("utf-8", "replace"))
    if not raw.endswith(b"\n"):
        sys.stdout.write("\n")
PY
