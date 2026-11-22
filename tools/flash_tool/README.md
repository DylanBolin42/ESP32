# ESP32-S3 Touch AMOLED 1.8 固件烧录工具

这是一个用于ESP32-S3 Touch AMOLED 1.8开发板的固件烧录工具，支持TUI界面选择模块、检查依赖、下载文件、烧录固件。

## 功能特性

- **模块化配置**: 所有模块信息（名称、描述、文件、依赖项）在JSON文件中声明
- **分类管理**: 模块按功能分类（系统核心、显示驱动、无线通信、传感器、存储、应用示例）
- **依赖解析**: 自动检查并补全模块依赖关系
- **GitHub集成**: 自动从GitHub仓库下载所需的固件文件
- **TUI界面**: 提供两种界面选择
  - 完整版：基于Textual的图形化TUI界面
  - 简化版：基于命令行的交互式界面
- **烧录支持**: 支持使用esptool.py烧录固件

## 目录结构

```
tools/flash_tool/
├── modules.json          # 模块配置文件
├── flash_tool.py        # 完整版TUI脚本
├── flash_tool_simple.py # 简化版脚本
├── requirements.txt     # Python依赖包
├── install.sh           # 安装脚本
├── run.sh               # 运行简化版
├── run_tui.sh           # 运行完整版TUI
└── README.md            # 说明文档
```

## 快速开始

### 1. 安装依赖

```bash
cd tools/flash_tool

# 方法一: 使用安装脚本
./install.sh

# 方法二: 手动安装
python3 -m venv venv
source venv/bin/activate
pip install -r requirements.txt
```

### 2. 运行工具

```bash
# 运行简化版 (推荐，无需额外依赖)
./run.sh

# 运行完整版TUI (需要textual库)
./run_tui.sh
```

## 使用流程

### 简化版流程

1. **主菜单**: 选择操作
   - 选择模块: 手动选择需要烧录的模块
   - 检查依赖: 检查选中模块的依赖关系
   - 下载文件: 从GitHub下载选中模块的文件
   - 生成报告: 查看烧录配置报告
   - 保存/加载配置: 保存或加载烧录配置
   - 快速烧录: 使用默认配置快速烧录
   - 自定义烧录: 完整的自定义烧录流程

2. **模块选择**:
   - 按数字选择分类
   - 按字母选择/取消选择模块
   - 全选/清空当前分类
   - 自动解析依赖

3. **依赖检查**:
   - 自动检测缺失的依赖
   - 选择自动或手动添加依赖

4. **文件下载**:
   - 从GitHub下载所有选中模块的文件
   - 显示下载进度

5. **烧录固件**:
   - 检查设备连接
   - 按地址顺序烧录模块
   - 显示烧录进度和结果

### 完整版TUI流程

1. **选择大类**: 使用Tab键切换分类
2. **选择小类**: 在当前分类中选择模块
3. **提交**: 点击提交按钮
4. **依赖解析**: 检查并自动补全依赖
5. **下载文件**: 从GitHub下载文件
6. **确认报告**: 查看并确认烧录配置
7. **设备确认**: 检查设备连接
8. **烧录**: 执行烧录操作

## 模块配置 (modules.json)

模块配置文件包含以下结构：

```json
{
  "categories": [
    {
      "name": "分类名称",
      "description": "分类描述",
      "icon": "图标",
      "modules": [
        {
          "id": "模块ID",
          "name": "模块名称",
          "description": "模块描述",
          "file": "文件路径",
          "address": "Flash地址",
          "required": true/false,
          "dependencies": ["依赖模块ID"],
          "github": {
            "repo": "GitHub仓库",
            "path": "文件路径",
            "branch": "分支"
          }
        }
      ]
    }
  ],
  "device": {
    "name": "设备名称",
    "flash_size": "Flash大小",
    "port": "串口路径",
    "baud_rate": "波特率",
    "default_modules": ["默认模块ID"]
  }
}
```

## 命令行参数

```bash
# 简化版
python flash_tool_simple.py [选项]

选项:
  --modules, -m  模块配置文件路径 (默认: modules.json)
  --port, -p     串口设备路径 (默认: /dev/ttyUSB0)
  --baud, -b     波特率 (默认: 115200)

# 完整版TUI
python flash_tool.py [选项]

选项:
  --modules, -m  模块配置文件路径 (默认: modules.json)
  --port, -p     串口设备路径 (默认: /dev/ttyUSB0)
  --baud, -b     波特率 (默认: 115200)
```

## 示例

### 快速烧录默认配置

```bash
./run.sh --modules modules.json
# 选择选项7: 快速烧录
```

### 自定义烧录特定模块

```bash
./run.sh --modules custom_modules.json
# 选择选项8: 自定义烧录
# 选择需要的模块
# 自动解析依赖
# 下载文件
# 烧录
```

### 使用不同的串口

```bash
./run.sh --port /dev/ttyACM0 --baud 921600
```

## 依赖项

### 必需依赖

- Python 3.7+
- pip
- requests: HTTP请求库
- pyserial: 串口通信库
- esptool: ESP32烧录工具

### 可选依赖 (完整版TUI)

- textual: TUI界面库

## 设备支持

- ESP32-S3-Touch-AMOLED-1.8 开发板
- 支持自定义模块配置
- 可扩展到其他ESP32设备

## 贡献

1. Fork仓库
2. 创建特性分支
3. 提交更改
4. 推送到分支
5. 创建Pull Request

## 许可证

MIT License

## 致谢

- [Waveshare](https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.8) - 官方示例和介绍
- [Espressif](https://github.com/espressif) - ESP32-IDF框架
- [Textual](https://github.com/Textualize/textual) - TUI界面库
