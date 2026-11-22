#!/bin/bash

# ESP32-S3 Touch AMOLED 1.8 固件烧录工具安装脚本

echo "=========================================="
echo "ESP32-S3 固件烧录工具安装"
echo "=========================================="
echo ""

# 检查Python版本
echo "检查Python版本..."
if command -v python3 &> /dev/null; then
    PYTHON=python3
elif command -v python &> /dev/null; then
    PYTHON=python
else
    echo "错误: 未找到Python解释器"
    exit 1
fi

echo "使用的Python: $PYTHON"
$PYTHON --version
echo ""

# 检查pip
echo "检查pip..."
if ! $PYTHON -m pip --version &> /dev/null; then
    echo "错误: pip未安装"
    echo "请先安装pip: $PYTHON -m ensurepip --upgrade"
    exit 1
fi
echo ""

# 创建虚拟环境
echo "创建虚拟环境..."
if [ ! -d "venv" ]; then
    $PYTHON -m venv venv
    echo "虚拟环境已创建"
else
    echo "虚拟环境已存在"
fi
echo ""

# 激活虚拟环境并安装依赖
echo "安装依赖包..."
if [ -f "requirements.txt" ]; then
    source venv/bin/activate
    pip install -r requirements.txt
    deactivate
    echo "依赖包安装完成"
else
    echo "错误: requirements.txt文件不存在"
    exit 1
fi
echo ""

# 检查esptool
echo "检查esptool..."
if command -v esptool.py &> /dev/null; then
    echo "✓ esptool.py 已安装"
else
    echo "安装esptool..."
    source venv/bin/activate
    pip install esptool
    deactivate
    echo "✓ esptool.py 安装完成"
fi
echo ""

echo "=========================================="
echo "安装完成!"
echo "=========================================="
echo ""
echo "使用方法:"
echo "  1. 激活虚拟环境: source venv/bin/activate"
echo "  2. 运行完整版TUI: python flash_tool.py"
echo "  3. 运行简化版: python flash_tool_simple.py"
echo ""
echo "快捷方式:"
echo "  ./run.sh        # 运行简化版"
echo "  ./run_tui.sh    # 运行完整版TUI"
echo ""
