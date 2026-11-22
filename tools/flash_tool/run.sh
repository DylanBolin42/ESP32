#!/bin/bash

# 运行简化版烧录工具

echo "启动ESP32-S3固件烧录工具 (简化版)..."
echo ""

if [ -d "venv" ]; then
    source venv/bin/activate
fi

python3 flash_tool_simple.py "$@"
