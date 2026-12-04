# ESP32-S3 桌面终端固件工程 (Desktop Terminal Firmware)

本工程是基于 **ESP-IDF** 的高可扩展、高模块化 ESP32-S3 固件架构项目，专门针对 **Waveshare ESP32-S3-Touch-AMOLED-1.8** 硬件平台设计。

设备今天做两件事：一是 **FIDO2 / CTAP2.1 passkey 认证器**（USB HID，屏上确认用户到场），
二是 **桌面终端**——时钟主页、应用菜单、下拉控制中心（亮度/音量/电量）、
倒计时/秒表/闹钟、microSD 音乐播放器（MP3 播放，M4A 仅解析元数据）。

---

## 1. 硬件平台与管脚定义 (Hardware Pinout)

* **芯片**: ESP32-S3R8 (双核 LX7, 8MB PSRAM 已按 Octal 80MHz 启用, 16MB Flash, USB OTG)
* **显示屏**: 1.8 吋 AMOLED (368x448 像素, **CO5300** QSPI 控制器——不是 SH8601)
* **触摸**: FT3168 (I2C `0x38`, 中断接 GPIO 21)；供电与复位受 TCA9554 的 0/1/2 脚控制
* **IO 扩展器**: TCA9554 (I2C `0x20`)
* **电源管理 (PMIC)**: AXP2101 (I2C `0x34`)
* **外部 RTC**: PCF85063 (I2C `0x51`)
* **音频 Codec**: ES8311 (I2C `0x18` + I2S)
* **六轴 IMU**: QMI8658 (I2C `0x6B`)，已接入 HAL 与 `ImuService`，当前没有前台 App 消费

### 引脚映射表 (Pinout Table)

下表是**实机核对后**的结果，权威来源是 `components/board/include/board_config.h`（唯一允许写引脚的地方）：

| 功能板块 | 总线 / 引脚类型 | GPIO 引脚定义 | 从机地址 / 备注 |
| :--- | :--- | :--- | :--- |
| **I2C 主总线** | I2C0 | `SDA: GPIO 15`, `SCL: GPIO 14` | 400 kHz，下列 I2C 器件共用 |
| **AXP2101 PMIC** | I2C0 | 无 GPIO 中断线接入 | 地址 `0x34`，控制屏与触摸供电 |
| **PCF85063 RTC** | I2C0 | — | 地址 `0x51`，BCD 实时时钟 |
| **ES8311 Audio** | I2C0 + I2S0 | `MCLK: 16`, `BCLK: 9`, `LRCK: 45`, `DOUT: 8`, `DIN: 10`, `PA_EN: 46` | 地址 `0x18`，DAC/ADC 与功放开关 |
| **TCA9554 扩展器** | I2C0 | — | 地址 `0x20`，0/1/2 脚输出控制触摸与显示的供电/复位 |
| **FT3168 触摸** | I2C0 + GPIO | `INT: GPIO 21` | 地址 `0x38`；**必须先由 TCA9554 上电**，否则整颗芯片在 I2C 上完全不应答 |
| **QMI8658 IMU** | I2C0 | — | 地址 `0x6B`（备用 `0x6A`），六轴加速度/陀螺 |
| **microSD** | SDMMC (1-bit) | `CMD: GPIO 1`, `CLK: GPIO 2`, `D0: GPIO 3` | 无卡检测脚、无 CS 线；挂载点 `/sdcard` |
| **AMOLED 显示屏** | QSPI | `CS: 12`, `PCLK: 11`, `D0: 4`, `D1: 5`, `D2: 6`, `D3: 7` | 368x448，无独立 RST 引脚，初始化走软件复位 |
| **板载 BOOT 按键** | GPIO | `BOOT: GPIO 0` | 低电平有效；用户到场确认的输入 |

> **历史教训**：本表此前把 GPIO 9–12 同时定义为 QSPI 与 I2S（物理上不可能），
> 还把面板 RST 写成 GPIO 21（与触摸中断冲突）；I2S 的 DOUT/DIN 也曾写反
> （10/8）。以上均已按官方 BSP 与实机核对修正。照资料抄表会一直点不亮屏或没声音，
> 以实机点亮 + I2C 扫描为准。

---

## 2. 预定义系统事件与解耦通信流 (Event Bus Specification)

所有组件解耦通信均基于 `EventBus`，系统预定义事件类型如下：

| 事件 ID 宏定义 | 十六进制值 | 事件类型描述 | 载荷结构 / 触发者 |
| :--- | :--- | :--- | :--- |
| `EVENT_SYS_BOOT_COMPLETE` | `0x0001` | 系统引导及全服务初始化完成 | 无载荷 (`main.cpp`) |
| `EVENT_KEY_PRESSED` | `0x0010` | 物理按键 (BOOT / Power) 按下 | 无载荷。**保留但未使用**：BOOT 键的 UI 语义由 `ButtonService` 以下面三个更精确的事件发布；CTAP2 的用户到场仍由 `main/ctap2_glue.c` 直接轮询 GPIO |
| `EVENT_KEY_BOOT_DOWN` | `0x0011` | BOOT 去抖后的按下沿 | 无载荷 (`ButtonService`)。安全弹窗显示期间不发布 |
| `EVENT_KEY_BOOT_UP` | `0x0012` | BOOT 去抖后的松开沿 | 无载荷 (`ButtonService`) |
| `EVENT_KEY_BOOT_LONG` | `0x0013` | BOOT 长按满 800 ms | 无载荷 (`ButtonService`)，每次按压只发一次 |
| `EVENT_BATTERY_UPDATE` | `0x0020` | PMIC 电池电量/状态更新 | `uint8_t percent` (`BatteryService`) |
| `EVENT_RTC_TICK` | `0x0030` | RTC 硬件时间每秒/每分 Tick | `rtc_time_t` (`RTCService`) |
| `EVENT_UI_SWIPE_DOWN` | `0x0040` | 从屏幕顶部下拉 | 无载荷 (`ui_input.c`)，用于打开控制中心 |
| `EVENT_UI_SWIPE_UP` | `0x0041` | **已停用**（原「从底部上滑返回」，改为 `0x0045` 横向右滑） | 编号留空不复用 |
| `EVENT_UI_TOUCH_DOWN` | `0x0042` | 手指按下 | `ui_touch_payload_t`（屏幕坐标，`services/ui_events.h`） |
| `EVENT_UI_TOUCH_MOVE` | `0x0043` | 手指移动 | 同上，坐标有变化才发布 |
| `EVENT_UI_TOUCH_UP` | `0x0044` | 手指抬起 | 同上，坐标为抬起点 |
| `EVENT_UI_SWIPE_RIGHT` | `0x0045` | 横向右滑（返回主界面） | 无载荷 (`ui_input.c`)。起点到终点横向 ≥ 100 px、纵向 ≤ 60 px |
| `EVENT_UI_TOUCH_LONG_PRESS` | `0x0046` | 触摸长按满 2 秒 | `ui_touch_payload_t`（长按点）。每次按压只发一次，**之后不再发本次 `TOUCH_UP`** |
| `EVENT_UI_IDLE` | `0x0050` | 提示/结果屏全部消失，可开始熄屏计时 | 无载荷 (`ui_prompt.c`) |
| `EVENT_UI_ACTIVITY` | `0x0051` | 出现提示/结果屏或有新请求，禁止熄屏 | 无载荷 (`ui_prompt.c`) |
| `EVENT_POWER_SCREEN_OFF` | `0x0052` | 显示输出已关闭，渲染应暂停 | 无载荷 (`PowerService`) |
| `EVENT_POWER_SCREEN_ON` | `0x0053` | 显示输出已点亮 | `bool`：是否吞掉本次唤醒输入 (`PowerService`) |
| `EVENT_POWER_WAKE_REQUEST` | `0x0054` | 熄屏期间发生触摸/按键，请求点亮屏幕 | 无载荷。由 `ui_input.c` / `button_service.c` 发布，它们同时吞掉这次输入 |
| `EVENT_POWER_HOLD` | `0x0055` | 某功能要求暂缓深睡（闹钟已启用、倒计时运行、音乐播放） | `power_hold_event_t`（`event_bus.h`） |
| `EVENT_TIMER_COUNTDOWN_DONE` | `0x0070` | 无载荷 (`TimerService`)，倒计时归零 |
| `EVENT_TIMER_ALARM_FIRED` | `0x0071` | `timer_alarm_event_t` (`TimerService`) |
| `EVENT_SECURITY_PROMPT_SHOWN` | `0x0100` | 安全确认弹窗已在屏幕上 | 无载荷 (`ui_prompt.c`)，BOOT/手势据此让位给 CTAP2 |
| `EVENT_SECURITY_PROMPT_HIDDEN` | `0x0101` | 安全确认弹窗已关闭 | 无载荷 (`ui_prompt.c`) |
| `EVENT_NOTIFICATION_POSTED`| `0x0200` | 全局系统通知发布 | `notification_payload_t` (`NotificationService`) |
| `EVENT_NETWORK_CONNECTED` | `0x0300` | 网络连接建立 | 无载荷 (`NetworkService`) |

### 解耦交互解构（以系统通知为例）

```text
[NotificationService]                      [EventBus]                           [UIService]
       |                                       |                                    |
       |--- 1. notification_service_post() --->|                                    |
       |    publish(EVENT_NOTIFICATION_POSTED) |--- 2. OnEvent(...) -------------->|
       |                                       |       Render Toast                 |
```

> 安全确认弹窗不在本图中：它此前由已删除的 `SecurityService` 发布 `EVENT_SECURITY_CONFIRM`
> 触发，是一条假链路。真正的用户到场由 `main/ctap2_glue.c` 直接轮询 BOOT 键完成；
> 屏上确认框的设计见
> `docs/superpowers/specs/2026-10-03-amoled-security-prompt-design.md` 第 7 节。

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
    ├── drivers/                    # [C] 芯片底层驱动 (axp2101, pcf85063, es8311, amoled_panel/CO5300, tca9554, touch_panel/FT3168)
    ├── hal_layer/                  # [C] 统一外设 HAL 接口与 Driver 对接缝合
    ├── ctap2/                      # [C] FIDO2/CTAP2.1 协议核心、CBOR 编解码、CTAPHID 传输
    ├── mkek/                       # [C] 设备主密钥：纯策略层 + eFuse/HMAC 后端层
    ├── event_bus/                  # [C/C++] 全局统一事件发布/订阅中心 (Pub/Sub)
    ├── services/                   # [C++] 业务服务层 (UIService, NotificationService 等) 与界面实现 ui_prompt.c
    ├── app_framework/              # [C++] App 纯虚基类与 AppManager 生命周期调度器
    ├── apps/                       # [C++] 独立业务 App：home / menu / control / countdown / stopwatch / alarm / music
    └── third_party/                # 第三方库隔离区：lvgl_adapter.c 把 LVGL 桥接到 display_hal；LVGL 本体由组件管理器拉取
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

## 6. UI 框架设计与 LVGL 隔离规范

### UI 访问规则
* **业务 App 严禁** 直接 `#include "lvgl.h"` 或调用任何 `lv_*` 原生函数。
* 所有图形操作必须通过 `UIService` 提供的抽象接口进行。
  App 的实际绘制走 `services/ui_draw.h`：矩形（含圆角/圆）、文本（14/24/28/48 四档）、
  以及用于逐像素动画的 RGB565 像素层。原语是保留模式的——静态内容建一次，
  每帧只就地更新变化的值，不要每帧新建对象。
  - `ui_service_create_app_canvas(app_name)` / `ui_service_destroy_app_canvas(canvas)` — App 画布生命周期
  - `ui_service_show_toast(title, message, ms, pos)` — 弹出 Toast 通知条
  - `ui_service_security_prompt_show(&p)` / `ui_service_security_prompt_dismiss()` — 安全确认弹窗（**只置标志，真正的界面创建在主任务里做，因此可从任意任务调用**）
  - `ui_service_show_security_result(result)` — 结果反馈（`SUCCEED` / `REJECTED` / `FAILED` 三态）
  - `ui_service_security_prompt_resolve(d)` / `ui_service_security_prompt_take_decision()` — 用户决定的共用结果槽

> 今天唯一往这个槽里写决定的是 `main/ctap2_glue.c` 轮询 BOOT 键。
> 触摸按钮要做的事情就是调用 `_resolve()`，不需要改弹窗本身。

### LVGL 隔离分层
```text
[App Layer]
    ↓ 只持有 ui_canvas_handle_t 句柄
[UIService (services/)]      ← LVGL 的唯一调用者（ui_prompt.c 画弹窗/结果/空闲画面）
    ↓ 调用 lvgl_adapter.h
[third_party/lvgl_adapter]   ← LVGL 与 display_hal 桥接适配器
    ↓ 调用 display_hal_flush()
[HAL Layer]
    ↓ 调用 amoled_panel_flush_area()
[Driver Layer (AMOLED CO5300)]
```

### LVGL 接入方式与刷新策略
LVGL **9.6** 由 IDF 组件管理器引入（`components/services/idf_component.yml` 里的
`lvgl/lvgl: ^9.6.0`），源码不在本仓库里 vendor。

刷新策略是**局部渲染 + 整屏传输**：

1. LVGL 按脏区域渲染进两块 40 行的 PSRAM 双缓冲（`LV_DISPLAY_RENDER_MODE_PARTIAL`）；
2. `flush_cb` 做 `lv_draw_rgb565_swap()` 字节交换后，把该区域拼进一张整屏 PSRAM 合成缓冲；
3. 主循环每轮只要合成缓冲被改过，就**整屏**传一次。

为什么不用局部窗口传输：本面板实测对任意小窗口的刷新会出毛边锯齿，整屏窗口稳定。
代价是每帧一次 368×448×2 = 322 KB 的传输，80 MHz QSPI 下约 14.7 ms，实测约 50 fps。

**单笔 SPI 事务上限 16 KB**（`amoled_panel.c` 的 `LCD_MAX_TRANSFER_BYTES`）。ESP32-S3 的
GPSPI DMA 读不到 PSRAM，`spi_master` 会为每笔事务先在内部 RAM 里分配一块同样大小的临时
DMA 缓冲再拷贝；整屏一次传完要求内部 RAM 有连续的 322 KB 空闲区间。启用 BLE 后实测内部
DMA 最大空闲块只剩 31 KB，整屏单笔传输每帧都返回 `ESP_ERR_NO_MEM`（屏幕一直黑）。16 KB
分块后由 esp_lcd 用多笔事务完成同一次整屏刷新（CS 保持有效），临时缓冲降到 16 KB。

> **字体坑**：`lv_font_conv` 默认输出压缩格式，而 `LV_USE_FONT_COMPRESSED` 默认是关的，
> 后果是字形被静默画成空白（不报错）。生成字体一律加 `--no-compress`。

---

## 7. 分区表 (partitions.csv)

16 MB flash，除 IDF 默认的三块之外多给两块，都是为了**出问题时还能看见发生了什么**：

| 分区 | 偏移 | 大小 | 用途 |
| :--- | :--- | :--- | :--- |
| `nvs` | `0x9000` | 24 KB | 与默认分区表同偏移，换表不丢数据 |
| `phy_init` | `0xF000` | 4 KB | 射频校准 |
| `factory` | `0x10000` | **4 MB** | 应用；接入 LVGL 后固件已超过 1 MB，原 1 MB 分区放不下 |
| `ctaplog` | `0x410000` | 64 KB | 日志镜像，USB 起不来时可脱离设备读出 |
| `coredump` | `0x420000` | 64 KB | panic 现场，事后 `idf.py coredump-info` 解调用栈 |

---

## 8. 桌面终端功能与服务

应用层由 `AppManager` 调度，前台 App 通过 `App::onEvent()` 消费触摸/按键；未消费时
按名称约定走默认导航（`home` / `menu` / `control`），详见 `AppManager.h`。

| App（注册名） | 作用 | 依赖服务 |
| :--- | :--- | :--- |
| `home` | 时钟主页：RTC 时间；长按钟面 2 秒用五个滚轮设时 | `RTCService` |
| `menu` | 按注册表自动枚举应用，两列网格切换 | `AppManager` |
| `control` | 顶部下拉进入：亮度/音量滑条、电池百分比、蓝牙扫描与连接 | `DeviceService`、`BatteryService`、`BleService` |
| `countdown` | 倒计时，BOOT 短按开始/暂停；长按时间 2 秒用滚轮设时长 | `TimerService` |
| `stopwatch` | 秒表与计次，BOOT 短按开始/计次/继续 | `TimerService` |
| `alarm` | 4 个闹钟：重复规则（每天/工作日/周末/自定义）、SD 卡自定义铃声；长按行 2 秒编辑 | `TimerService`、`MusicService` |
| `music` | SD 卡曲库、拖动滚动列表、筛选、播放控制 | `MusicService` |
| `ring` | 闹钟触发的整屏响铃界面，覆盖当前任何界面；**不是菜单入口** | `TimerService` |

导航总则：**BOOT 短按由前台 App 用**（开始/暂停/计次/播放暂停），**BOOT 长按
（800 ms）在任何界面都回主界面**，**横向右滑**同样回主界面。这条逃逸路径是实机
验证时补的：倒计时这类界面会把 BOOT 短按全部消费掉，没有它就只能重启设备。
主页上短按 BOOT 打开应用菜单；控制中心里短按 BOOT 关闭面板。

**触摸编辑一律是长按 2 秒**：单击只用来选中/启停，不再进入编辑。时钟、倒计时、
闹钟的设值都用 `components/apps/include/UiWidgets.h` 里的 `UiWheel`（竖直滚轮），
音乐列表用同一文件里的 `UiScrollList`（可拖动滚动、吸附、滚动条）。两者都是用
`ui_draw` 原语自己按帧挪位置的保留模式控件，不是 LVGL 控件。

`ring` 由 `AppManager` 订阅 `EVENT_TIMER_ALARM_FIRED` 后强制切换进来，关闭时
（Dismiss / 短按 BOOT）切回响铃前所在界面。响铃期间 BOOT 长按被忽略——否则
铃声还在响、界面已经被送回主页，用户既看不到也关不掉。

几个必须知道的实现约定：

- **计时状态在服务里，不在 App 里**：`AppManager::switchToApp()` 会销毁旧 App，
  所以倒计时/秒表/闹钟必须由 `TimerService` 持有，切界面不停表。
- **音频通路走租约**：音乐播放器与闹钟响铃共用 ES8311。两边都必须
  `audio_hal_acquire(owner, rate)` / `audio_hal_release(owner)`，最后一个使用方
  归还时才真正关闭 codec。闹钟触发时 `MusicService` 订阅
  `EVENT_TIMER_ALARM_FIRED` 主动停播并归还租约，让铃声能拿到通路（关闭闹钟后
  **不会**自动恢复音乐）；自定义铃声打不开时回退到内置方波。
- **蓝牙是 BLE central**：`BleService` 经 `ble_hal` 驱动 NimBLE，只做扫描、
  连接与断开（不做外设/广播）。控制中心里的「Bluetooth」行进入全屏页；
  BLE 初始化失败只降级为 `Off`，不影响开机。
  `CONFIG_BT_NIMBLE_EXT_ADV=y` 与 `CONFIG_BT_NIMBLE_TRANSPORT_EVT_SIZE=257`
  必须成对出现：前者让主机收到 LE 扩展广播（只发扩展广播的新设备否则永远
  扫不到），后者的 Kconfig 默认值只对该符号从未被写过时生效——旧的 `sdkconfig`
  里它已经被固化成 70，扫到扩展广播时 NimBLE 会打印 HCI 缓冲超限并复位主机。
- **音量只有一个真相源**：硬件。持久化归控制中心 App（键 `volume`），
  `MusicService` 只下发不落盘；开机由 `services_init_all()` 这个装配点读回并注入，
  所以不必打开一次控制中心才生效。
- **MP3 时长优先取 VBR 头里的帧数**：`Xing` / `Info` / `VBRI` 头记录了精确的
  总帧数，按每帧采样数换算即可；没有 VBR 头才退回 ID3 的 `TLEN`，再退回
  「文件大小 ÷ 首帧码率」。最后这条只对 CBR 成立——VBR 文件的第一个帧就是
  Xing 头帧，它声明的码率往往是最低档（32 kbps），直接拿来估算会把 4 分 39 秒
  算成 20 分 29 秒。
- **SD 卡不是必需品**：未插卡时 `MusicService` 初始化仍返回成功，界面显示
  `"No SD card"`，其它功能不受影响。
- **SD 卡支持 FAT32 与 exFAT**：项目复制了 ESP-IDF 的 `fatfs` 组件到
  `components/fatfs/` 并打开 `FF_FS_EXFAT`（上游固定为 0，且无 Kconfig 开关）。
  出厂 64 GB 以上的卡普遍是 exFAT，不开启时挂载返回 `FR_NO_FILESYSTEM(13)`。
  文件名编码设为 UTF-8，否则中文目录名会变成 `?` 而无法扫描。为什么整份复制、
  如何随 IDF 升级、许可与专利注意事项见 `components/fatfs/README.md`。
---

## 9. 电源管理：自动熄屏与深睡

策略由 `components/services/PowerService.c` 统一决策，HAL 接缝在
`components/hal_layer/power_hal.c`，真正的深睡入口是
`components/board/board.c::board_sleep()`。

- **空闲熄屏**：任何界面（时钟主页、菜单、控制中心等）在无触摸/按键操作
  默认 30 秒（`CONFIG_POWER_SCREEN_OFF_TIMEOUT_S`）后熄屏。安全提示屏、
  结果屏与闹钟响铃界面期间永不熄屏。
- **深睡**：插着 USB 时只熄屏。拔线后，熄屏满 5 分钟
  （`CONFIG_POWER_DEEP_SLEEP_DELAY_S`）且 PMIC 确认 VBUS 不在，才进入深睡。
  **有闹钟启用、倒计时/秒表运行或音乐正在播放时不会深睡**——深睡会停掉这些
  功能，它们通过 `EVENT_POWER_HOLD` 明确要求暂缓。
- **唤醒源**：触摸 INT（GPIO21）与 BOOT 键（GPIO0），
  `esp_sleep_enable_ext1_wakeup(..., ESP_EXT1_WAKEUP_ANY_LOW)`。
  AXP2101 的 IRQ 未接入 GPIO，因此**插回 USB 不会唤醒深睡**。
- **唤醒输入**：点亮屏幕的那一次触摸/按键只用于唤醒，不传给 LVGL、手势识别或 App；
  主机发来的 CTAP2 提示请求会点亮屏幕，但不吞触摸。
- **唤醒路径**：熄屏时 `ui_input.c` / `button_service.c` 仍照常轮询，发现触摸/
  按键后发布 `EVENT_POWER_WAKE_REQUEST`，并吞掉这次输入直到松开。
- **可观测性**：`board_init()` 会打印 RTC 内存里的深睡唤醒计数，以及本次是
  GPIO21（触摸）还是 GPIO0（BOOT）唤醒；`PowerService` 每 30 秒打印一次运行
  诊断（RTC 唤醒累计 + NVS 深睡尝试次数）。拔线、拔线后熄屏、深睡尝试三个阶段
  计数写入 NVS（命名空间 `powerdiag`），USB 复位清掉 RTC 内存后仍能查。
  未接电流表时，这是验证深睡是否发生的依据。

硬约束：

- `DCDC1` 输出 `VCC3V3`，同时供给 ESP32、TCA9554、触摸与显示模块。
  代码层硬禁止关闭该轨；关掉等于整板断电，而本板没有 RESET 键。
- PMIC 探测或状态读取失败时降级：熄屏照常工作，**自动深睡禁用**，
  绝不在未知电源状态下睡过去。
- 熄屏与深睡都不切 `DCDC1`，否则触摸控制器断电，深睡就没有唤醒源了。
- 未启用 `CONFIG_PM_ENABLE` / DFS。AMOLED 是主要耗电项，CPU 调频留作后续独立评估。
