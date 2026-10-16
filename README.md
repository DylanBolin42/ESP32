# ESP32-S3 桌面终端固件工程 (Desktop Terminal Firmware)

本工程是基于 **ESP-IDF** 的高可扩展、高模块化 ESP32-S3 固件架构项目，专门针对 **Waveshare ESP32-S3-Touch-AMOLED-1.8** 硬件平台设计。

---

## 1. 硬件平台与管脚定义 (Hardware Pinout)

* **芯片**: ESP32-S3R8 (双核 LX7, 8MB PSRAM, 16MB Flash, USB OTG)
* **电源管理 (PMIC)**: AXP2101 (I2C 0x34)
* **外部 RTC**: PCF85063 (I2C 0x51)
* **音频 Codec**: ES8311 (I2C 0x18 + I2S)
* **显示屏**: 1.8 吋 AMOLED (368x448 像素, SH8601 QSPI 控制器)

### 引脚映射表 (Pinout Table)

| 功能板块 | 总线 / 引脚类型 | GPIO 引脚定义 | 从机地址 / 备注 |
| :--- | :--- | :--- | :--- |
| **I2C 主总线** | I2C0 | `SDA: GPIO 3`, `SCL: GPIO 4` | 400kHz, 挂载 AXP2101, PCF85063, ES8311 |
| **AXP2101 PMIC** | I2C0 | `IRQ: GPIO 21` | 地址 `0x34`，控制 ALDO1 (3.3V), BLDO1 (屏供电) |
| **PCF85063 RTC** | I2C0 | `INT: GPIO 14` | 地址 `0x51`，BCD 实时时钟 |
| **ES8311 Audio** | I2C0 + I2S0 | `MCLK: 16`, `BCLK: 9`, `LRCK: 10`, `DOUT: 11`, `DIN: 12`, `PA_EN: 46` | 地址 `0x18`，DAC/ADC 增益控制与功放开关 |
| **AMOLED 显示屏**| QSPI 总线 | `CS: 9`, `PCLK: 10`, `D0: 11`, `D1: 12`, `D2: 13`, `D3: 14`, `RST: 21` | 368x448 像素，DMA 刷写 |
| **板载物理按键** | GPIO / Interrupt | `BOOT: GPIO 0`, `Power: AXP2101 IRQ` | 低电平触发 |

---

## 2. 预定义系统事件与解耦通信流 (Event Bus Specification)

所有组件解耦通信均基于 `EventBus`，系统预定义事件类型如下：

| 事件 ID 宏定义 | 十六进制值 | 事件类型描述 | 载荷结构 / 触发者 |
| :--- | :--- | :--- | :--- |
| `EVENT_SYS_BOOT_COMPLETE` | `0x0001` | 系统引导及全服务初始化完成 | 无载荷 (`main.cpp`) |
| `EVENT_KEY_PRESSED` | `0x0010` | 物理按键 (BOOT / Power) 按下 | 无载荷 (`ButtonHAL`) |
| `EVENT_BATTERY_UPDATE` | `0x0020` | PMIC 电池电量/状态更新 | `uint8_t percent` (`BatteryService`) |
| `EVENT_RTC_TICK` | `0x0030` | RTC 硬件时间每秒/每分 Tick | `rtc_time_t` (`RTCService`) |
| `EVENT_SECURITY_CONFIRM` | `0x0100` | FIDO2 / 安全验证二次确认请求 | `security_confirm_req_t` (`SecurityService`) |
| `EVENT_NOTIFICATION_POSTED`| `0x0200` | 全局系统通知发布 | `notification_payload_t` (`NotificationService`) |
| `EVENT_NETWORK_CONNECTED` | `0x0300` | 网络连接建立 | 无载荷 (`NetworkService`) |

### 解耦交互解构（以 FIDO2 人机验证为例）：

```text
[SecurityService]                          [EventBus]                           [UIService]
       |                                       |                                    |
       |--- 1. security_confirm() ------------>|                                    |
       |    publish(EVENT_SECURITY_CONFIRM)    |--- 2. OnEvent(EVENT_SECURITY_CONFIRM)->|
       |                                       |       Render Security Modal Prompt |
       |                                       |                                    |
       |<-- 4. OnEvent(EVENT_KEY_PRESSED) <----|                                    |
       |       Passes Human Verification       |                                    |
                                               ^
                                               | (3. User Presses BOOT Key)
                                         [Button HAL]
```

---

## 3. 软件架构拓扑与层级关系

系统遵循单一向下依赖管道，严禁跨层越级调用：

$$\text{App Layer} \longrightarrow \text{Service Layer} \longrightarrow \text{HAL Layer} \longrightarrow \text{Driver Layer} \longrightarrow \text{Board / BSP}$$

```text
firmware/
├── CMakeLists.txt                  # 顶层 CMake 构建脚本
├── README.md                       # 硬件与软件架构主文档
├── CONTRIBUTING.md                 # 开发规范指南
├── main/                           # 系统引导与 app_main 主循环
└── components/
    ├── board/                      # [C/C++] BSP 板级硬件、I2C 总线初始化与低功耗控制
    │   └── include/board_config.h  # 板级全局硬件引脚映射配置
    ├── drivers/                    # [C] 芯片底层驱动 (axp2101, pcf85063, es8311, amoled_sh8601)
    ├── hal_layer/                  # [C] 统一外设 HAL 接口与 Driver 对接缝合
    ├── ctap2/                      # [C] FIDO2/CTAP2.1 协议核心、CBOR 编解码、CTAPHID 传输
    ├── mkek/                       # [C] 设备主密钥：纯策略层 + eFuse/HMAC 后端层
    ├── event_bus/                  # [C/C++] 全局统一事件发布/订阅中心 (Pub/Sub)
    ├── services/                   # [C++] 业务服务层 (SecurityService, UIService, NotificationService 等)
    ├── app_framework/              # [C++] App 纯虚基类与 AppManager 生命周期调度器
    ├── apps/                       # [C++] 独立业务 App (ClockApp, AIClientApp, LinuxMonitorApp)
    └── third_party/                # 第三方库隔离区（当前只有本项目自己的 adapter 与桩，见该目录 README）
```

---

## 4. 设备主密钥（MKEK）

主密钥不落盘，由 eFuse 中一枚读保护的密钥块派生：

```
MKEK = HMAC-SHA256(eFuse BLOCK_KEY5, "ctap2-mkek-v1")
```

**未完成预置的设备会拒绝签发凭据与签名**（`GetInfo` 仍会应答，便于诊断）。
预置仪式与验收流程见 [`docs/mkek-provisioning.md`](docs/mkek-provisioning.md)，
设计依据见 [`docs/superpowers/specs/2026-10-03-mkek-hardening-design.md`](docs/superpowers/specs/2026-10-03-mkek-hardening-design.md)。

---

## 5. 开发与注释规范

所有导出 C 函数及 C++ 方法均严格包含规范的简体中文 Doxygen 注释：

```cpp
/**
 * @brief 函数功能说明
 * 
 * @details
 * 传入参数：
 *   - param: [in] 入参说明
 * 做哪些处理：详细内部业务与算法逻辑步骤
 * 返回哪些值：
 *   - ESP_OK: 成功
 *   - ESP_FAIL: 失败原因说明
 */
```

---

## 6. UI 框架设计与 LVGL 隔离规范 (Phase 4)

### UI 访问规则
* **业务 App 严禁** 直接 `#include "lvgl.h"` 或调用任何 `lv_*` 原生函数。
* 所有图形操作必须通过 `UIService` 提供的抽象接口进行，例如：
  - `ui_service_create_app_canvas(app_name)` — 申请 App 专属绘制区域
  - `ui_service_show_toast(title, message, ms, pos)` — 弹出 Toast 通知条
  - `ui_service_show_security_modal(prompt, timeout_ms)` — 弹出安全确认模态弹窗

### LVGL 隔离分层
```text
[App Layer]
    ↓ 只持有 ui_canvas_handle_t 句柄
[UIService (services/)]      ← LVGL 的唯一调用者
    ↓ 调用 lvgl_adapter.h
[third_party/lvgl_adapter]   ← LVGL 与 display_hal 桥接适配器
    ↓ 调用 display_hal_flush()
[HAL Layer]
    ↓ 调用 amoled_sh8601_flush_area()
[Driver Layer (AMOLED SH8601)]
```

### LVGL 接入方式
1. 将 LVGL 库放置于 `components/third_party/lvgl/`（Git Submodule 或 IDF Component Manager）
2. 在 `lvgl_adapter.c` 中取消注释预留的真实 LVGL 初始化代码
3. 无需修改任何 `services/`、`apps/`、`app_framework/` 代码
