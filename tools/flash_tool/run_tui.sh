#!/bin/bash

# 运行完整版TUI烧录工具

echo "启动ESP32-S3固件烧录工具 (完整版TUI)..."
echo ""

if [ -d "venv" ]; then
    source venv/bin/activate
fi

python3 flash_tool.py "$@"
