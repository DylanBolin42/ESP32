#!/bin/bash
# 在宿主机上编译并运行 mkek 派生策略的对抗性用例。
# 不需要 ESP32 硬件，也不进入 ESP-IDF 构建系统——策略层刻意不包含任何 IDF 头，
# 所以只要它还能被普通 gcc 编出来，就说明"策略没有偷偷依赖硬件"这件事仍然成立。

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MKEK_DIR="$(dirname "$HERE")"

CC="${CC:-gcc}"

echo "=== 编译 mkek 策略与用例（宿主 $($CC --version | head -1)）==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 -g \
    -I "$MKEK_DIR/include" \
    -I "$MKEK_DIR/priv_include" \
    -o "$HERE/mkek_policy_test" \
    "$HERE/mkek_policy_test.c" \
    "$MKEK_DIR/mkek_policy.c"

echo "=== 运行 ==="
"$HERE/mkek_policy_test"
