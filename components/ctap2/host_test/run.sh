#!/bin/bash
# 在宿主机上编译并运行 cbor_min 的交叉验证。
# 不需要 ESP32 硬件，也不进入 ESP-IDF 构建系统。
#
# 用法: ./run.sh
#   PYTHON 环境变量可指定 Python 解释器（需已安装 cbor2），
#   默认使用 ESP-IDF 自带的 Python 环境。

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CTAP2_DIR="$(dirname "$HERE")"

CC="${CC:-gcc}"
PYTHON="${PYTHON:-/home/bolin/.espressif/python_env/idf5.5_py3.14_env/bin/python}"

if ! command -v "$PYTHON" >/dev/null 2>&1; then
    PYTHON="python3"
fi

echo "=== 编译 cbor_min 与测试工具（宿主 $($CC --version | head -1)）==="
"$CC" -std=c11 -Wall -Wextra -O1 -g \
    -I "$CTAP2_DIR/include" \
    -o "$HERE/cbor_host_test" \
    "$HERE/cbor_host_test.c" \
    "$CTAP2_DIR/cbor_min.c"

echo "=== 与 cbor2 对拍 ==="
"$PYTHON" "$HERE/cbor_reference.py" "$HERE/cbor_host_test"

echo "=== 编译并运行 rpId 字符集与显示净化用例（spec 8.2 A）==="
"$CC" -std=c11 -Wall -Wextra -O1 -g \
    -I "$CTAP2_DIR/include" \
    -o "$HERE/text_safety_test" \
    "$HERE/text_safety_test.c" \
    "$CTAP2_DIR/ctap2_text.c"
"$HERE/text_safety_test"
