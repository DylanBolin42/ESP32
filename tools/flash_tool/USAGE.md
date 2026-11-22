# ESP32-S3 Touch AMOLED 1.8 固件烧录工具使用指南

## 📋 概述

这是一个功能强大的ESP32-S3 Touch AMOLED 1.8开发板固件烧录工具，提供两种界面选择：
- **完整版TUI**：基于Textual库的图形化终端界面
- **简化版**：基于命令行的交互式界面

## 🚀 快速开始

### 1. 安装依赖

```bash
cd tools/flash_tool

# 方法一：使用安装脚本（推荐）
./install.sh

# 方法二：手动安装
python3 -m venv venv
source venv/bin/activate  # Windows: venv\Scripts\activate
pip install -r requirements.txt
```

### 2. 运行工具

```bash
# 运行简化版（推荐，无需额外依赖）
./run.sh

# 运行完整版TUI（需要textual库）
./run_tui.sh
```

## 📖 简化版使用指南

### 主菜单

```
============================================================
ESP32-S3 Touch AMOLED 1.8 固件烧录工具
============================================================

主菜单:
  1. 选择模块
  2. 检查依赖
  3. 下载文件
  4. 生成报告
  5. 保存配置
  6. 加载配置
  7. 快速烧录 (使用默认配置)
  8. 自定义烧录
  9. 退出
```

### 操作说明

#### 1. 选择模块

```
模块选择界面
============================================================

分类:
  1. 🔧 系统核心 - ESP32-S3系统核心组件
  2. 📺 显示驱动 - AMOLED显示屏驱动和图形库
  3. 📶 无线通信 - WiFi、Bluetooth和网络功能
  4. 🌡️ 传感器 - 各类传感器驱动和应用
  5. 💾 存储 - 文件系统和数据存储
  6. 🎮 应用示例 - 完整的应用示例程序

当前分类: 系统核心

模块列表:
  1. ✓ • Bootloader [必须]
     ESP32-S3引导程序，必须烧录
  2. ✓ • 分区表 [必须]
     Flash分区表配置
  3. ○ • OTA初始数据
     OTA更新所需的初始数据

操作:
  [1-9] 选择分类
  [a-z] 选择/取消选择模块
  [s] 全选
  [c] 清空
  [d] 解析依赖
  [n] 下一步
  [q] 返回
  [h] 帮助
```

**操作说明：**
- 按数字键选择分类（1-6）
- 按字母键选择/取消选择模块（a=第1个模块, b=第2个模块, ...）
- `s` 全选当前分类的可选模块
- `c` 清空当前分类的可选模块
- `d` 检查并解析依赖关系
- `n` 提交选择
- `q` 返回主菜单

#### 2. 检查依赖

系统会自动检查选中模块的依赖关系，并提示缺失的依赖。

```
⚠ 发现 2 个缺失的依赖:
  - 显示驱动
  - 触摸驱动

是否自动添加缺失的依赖? (y/n): 
```

输入 `y` 会自动添加所有缺失的依赖模块。

#### 3. 下载文件

从GitHub下载所有选中模块的文件：

```
开始下载文件...
  下载: 显示驱动 (lib/display/display_driver.a)...
  ✓ 成功下载 显示驱动
  下载: LVGL图形库 (lib/graphics/lvgl.a)...
  ✓ 成功下载 LVGL图形库
  ...

下载完成: 5/5 个文件
```

下载的文件会保存到 `downloaded/` 目录中。

#### 4. 生成报告

查看详细的烧录配置报告：

```
============================================================
ESP32-S3 Touch AMOLED 1.8 烧录报告
============================================================

设备配置:
  设备: ESP32-S3-Touch-AMOLED-1.8
  Flash大小: 8MB
  串口: /dev/ttyUSB0
  波特率: 115200

选中模块:
  系统核心:
    • Bootloader (ESP32-S3引导程序，必须烧录)
      文件: downloaded/bootloader/bootloader.bin
      地址: 0x0
    • 分区表 (Flash分区表配置)
      文件: downloaded/partition_table/partition-table.bin
      地址: 0x8000
  显示驱动:
    • 显示驱动 (AMOLED 1.8寸屏幕驱动)
      文件: downloaded/lib/display/display_driver.a
      地址: 0x10000

依赖关系:
  ✓ 所有依赖都已满足

下载状态:
  ✓ 已下载 5 个文件

============================================================
```

#### 5. 保存/加载配置

保存当前选择的模块配置：
```
输入配置文件名 (默认: flash_config.json): 
```

加载之前保存的配置：
```
输入配置文件名 (默认: flash_config.json): 
```

#### 6. 快速烧录

使用默认配置（bootloader + partition_table）快速烧录：

```
正在检查设备连接...
✓ 设备在 /dev/ttyUSB0 连接正常

开始烧录固件...
✓ esptool.py 版本: 4.5.0
烧录模块: Bootloader (bootloader/bootloader.bin) @ 0x0
  命令: esptool.py --port /dev/ttyUSB0 --baud 115200 write_flash 0x0 downloaded/bootloader/bootloader.bin
  ✓ 成功烧录 Bootloader
烧录模块: 分区表 (partition_table/partition-table.bin) @ 0x8000
  ✓ 成功烧录 分区表

✓ 所有模块烧录完成!
```

#### 7. 自定义烧录

完整的自定义烧录流程：
1. 选择模块
2. 检查并修复依赖
3. 生成报告确认
4. 下载文件
5. 检查设备
6. 烧录固件

### 8. 退出

退出工具。

## 🎨 完整版TUI使用指南

完整版TUI提供更直观的图形化界面，支持鼠标操作。

### 界面布局

```
┌─────────────────────────────────────────────────────────────┐
│  ESP32-S3 Touch AMOLED 1.8          [选择模块] [检查依赖] │
├─────────────────────────────────────────────────────────────┤
│  [系统核心] [显示驱动] [无线通信] [传感器] [存储] [应用示例] │
├─────────────────────────────────────────────────────────────┤
│  ✓ [•] Bootloader                                         │
│    ESP32-S3引导程序，必须烧录                              │
│  ✓ [•] 分区表                                             │
│    Flash分区表配置                                        │
│  ○ [•] OTA初始数据                                        │
│    OTA更新所需的初始数据                                   │
│                                                                 │
│  [全选] [反选] [清空] [提交] [返回]                        │
└─────────────────────────────────────────────────────────────┘
```

### 操作说明

- **Tab键**: 切换分类
- **上下箭头**: 导航模块列表
- **空格**: 选择/取消选择模块
- **Enter**: 提交
- **Esc**: 返回
- **全选**: 选择当前分类的所有可选模块
- **反选**: 反转当前分类的模块选择状态
- **清空**: 取消选择当前分类的所有可选模块

## 📊 模块配置说明

### 分类结构

| 分类 | 描述 | 图标 |
|------|------|------|
| 系统核心 | ESP32-S3系统核心组件 | 🔧 |
| 显示驱动 | AMOLED显示屏驱动和图形库 | 📺 |
| 无线通信 | WiFi、Bluetooth和网络功能 | 📶 |
| 传感器 | 各类传感器驱动和应用 | 🌡️ |
| 存储 | 文件系统和数据存储 | 💾 |
| 应用示例 | 完整的应用示例程序 | 🎮 |

### 系统核心模块

| 模块 | 描述 | 地址 | 必须 | 依赖 |
|------|------|------|------|------|
| bootloader | ESP32-S3引导程序 | 0x0 | ✓ | 无 |
| partition_table | Flash分区表配置 | 0x8000 | ✓ | bootloader |
| ota_data | OTA更新初始数据 | 0x11000 | ✗ | partition_table |

### 显示驱动模块

| 模块 | 描述 | 地址 | 必须 | 依赖 |
|------|------|------|------|------|
| display_driver | AMOLED 1.8寸屏幕驱动 | 0x10000 | ✗ | partition_table |
| lvgl | LVGL图形库 | 0x20000 | ✗ | display_driver |
| touch_driver | 电容触摸屏驱动 | 0x30000 | ✗ | 无 |
| ui_demo | 触摸屏UI演示程序 | 0x40000 | ✗ | lvgl, touch_driver |

### 无线通信模块

| 模块 | 描述 | 地址 | 必须 | 依赖 |
|------|------|------|------|------|
| wifi_firmware | ESP32-S3 WiFi固件 | 0x50000 | ✗ | 无 |
| http_client | HTTP/HTTPS客户端库 | 0x60000 | ✗ | wifi_firmware |
| mqtt_client | MQTT协议客户端 | 0x70000 | ✗ | wifi_firmware |
| ble_stack | BLE协议栈 | 0x80000 | ✗ | 无 |

### 传感器模块

| 模块 | 描述 | 地址 | 必须 | 依赖 |
|------|------|------|------|------|
| temperature_sensor | DS18B20温度传感器 | 0x90000 | ✗ | 无 |
| imu_sensor | 6轴惯性测量单元 | 0xA0000 | ✗ | 无 |
| environment_sensor | BME280温湿度气压传感器 | 0xB0000 | ✗ | 无 |

### 存储模块

| 模块 | 描述 | 地址 | 必须 | 依赖 |
|------|------|------|------|------|
| spiffs | SPIFFS文件系统 | 0xC0000 | ✗ | partition_table |
| fatfs | FAT32文件系统 | 0xD0000 | ✗ | 无 |
| nvs | 非易失性存储 | 0xE0000 | ✗ | partition_table |

### 应用示例模块

| 模块 | 描述 | 地址 | 必须 | 依赖 |
|------|------|------|------|------|
| weather_station | WiFi天气站应用 | 0x100000 | ✗ | wifi_firmware, http_client, display_driver, lvgl, bme280 |
| music_player | SD卡音乐播放器 | 0x110000 | ✗ | fatfs, display_driver, touch_driver |
| game_console | 简易游戏机 | 0x120000 | ✗ | display_driver, touch_driver, lvgl |
| iot_controller | 物联网控制器 | 0x130000 | ✗ | wifi_firmware, mqtt_client, display_driver, touch_driver |

## 🔧 自定义模块配置

### 修改modules.json

你可以编辑 `modules.json` 文件来添加、修改或删除模块：

```json
{
  "categories": [
    {
      "name": "我的分类",
      "description": "自定义分类描述",
      "icon": "🎯",
      "modules": [
        {
          "id": "my_module",
          "name": "我的模块",
          "description": "自定义模块描述",
          "file": "path/to/my_module.bin",
          "address": "0x100000",
          "required": false,
          "dependencies": ["bootloader", "partition_table"],
          "github": {
            "repo": "myusername/myrepo",
            "path": "build/my_module.bin",
            "branch": "main"
          }
        }
      ]
    }
  ]
}
```

### 配置说明

| 字段 | 类型 | 说明 |
|------|------|------|
| id | string | 模块唯一标识符 |
| name | string | 模块显示名称 |
| description | string | 模块描述 |
| file | string | 文件路径 |
| address | string | Flash地址（十六进制） |
| required | boolean | 是否必须模块 |
| dependencies | array | 依赖模块ID列表 |
| github | object | GitHub配置 |
| github.repo | string | GitHub仓库（格式：owner/repo） |
| github.path | string | 文件在仓库中的路径 |
| github.branch | string | 分支名称 |

## 🐛 故障排除

### 常见问题

#### 1. 设备连接失败

**问题：** 设备检查时提示连接失败

**解决方案：**
- 检查USB线缆是否连接正常
- 检查串口是否被其他程序占用
- 尝试更换USB端口
- 在Linux下，检查用户是否有访问串口的权限：
  ```bash
  sudo usermod -a -G dialout $USER
  sudo usermod -a -G tty $USER
  ```
- 重新启动计算机

#### 2. esptool.py未找到

**问题：** 提示esptool.py未安装

**解决方案：**
```bash
pip install esptool
```

#### 3. 文件下载失败

**问题：** 从GitHub下载文件失败

**解决方案：**
- 检查网络连接
- 确认GitHub仓库和路径是否正确
- 尝试使用代理：
  ```bash
  export https_proxy=http://proxy.example.com:8080
  ```
- 检查GitHub API限制

#### 4. 烧录失败

**问题：** 烧录过程中出现错误

**解决方案：**
- 检查设备是否处于烧录模式（BOOT按键按下）
- 检查串口波特率是否正确
- 检查Flash地址是否冲突
- 尝试降低波特率（如115200 → 57600）
- 检查文件是否完整

#### 5. 依赖解析错误

**问题：** 依赖解析出现循环依赖

**解决方案：**
- 检查modules.json中的依赖配置
- 确保没有循环依赖
- 手动选择需要的模块

### 日志文件

工具会在运行过程中生成日志信息，可以查看终端输出来诊断问题。

## 📚 示例

### 示例1：烧录天气站应用

```bash
# 启动工具
./run.sh

# 选择选项8: 自定义烧录
# 选择模块: weather_station
# 自动添加依赖: wifi_firmware, http_client, display_driver, lvgl, bme280
# 下载所有文件
# 烧录到设备
```

### 示例2：烧录音乐播放器

```bash
./run.sh
# 选择模块: music_player
# 自动添加依赖: fatfs, display_driver, touch_driver
# 下载文件
# 烧录
```

### 示例3：只烧录系统核心

```bash
./run.sh
# 选择选项7: 快速烧录
# 自动烧录 bootloader 和 partition_table
```

## 🎯 最佳实践

1. **始终烧录系统核心模块**：bootloader和partition_table是必须的
2. **检查依赖关系**：在烧录前确保所有依赖都已满足
3. **验证文件完整性**：下载完成后检查文件大小和MD5校验和
4. **备份配置**：在烧录前保存配置文件
5. **测试连接**：在烧录前检查设备连接
6. **按地址顺序烧录**：工具会自动按地址顺序烧录模块

## 📞 获取帮助

- 查看README.md了解更多信息
- 检查modules.json配置文件
- 运行测试脚本：`python3 test_tool.py`
- 查看官方文档：https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.8

## 📝 版本信息

- 当前版本：1.0.0
- 最后更新：2024年
- 兼容设备：ESP32-S3-Touch-AMOLED-1.8

---

**注意：** 本工具仅供学习和开发使用，请确保在烧录前备份重要数据。
