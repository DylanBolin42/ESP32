# 桌面终端功能设计（2026-11-15）

本文件记录把设备从「纯 FIDO2 认证器」扩展为「认证器 + 桌面终端」时定下的边界。
所有实现分支都以它为准；与代码冲突时先改本文件再改代码。

## 目标与非目标

**做**：时钟（掉电保持）、时钟主界面、应用菜单、倒计时/秒表/闹钟、
下拉控制中心（亮度/音量/电量）、microSD 音乐播放器（MP3 播放、M4A 元数据解析）。

**不做**（本次明确排除，不要顺手加）：

- AAC 解码。M4A 只解析容器与元数据，界面必须明确标「暂不支持 AAC 播放」。
- RTC 中断唤醒闹钟。PCF85063 的 INT 未引出，闹钟只在设备醒着时响。
- WiFi / NTP。时间来自 PCF85063 + 触摸设置，不引入联网面。
- `clientPin` / 内置 UV。`GetInfo` 继续报 `rk:false`。
- 中文字体。界面文案统一英文，日志与注释仍是简体中文。

## 输入模型与事件路由

- **触摸为主**：菜单、列表、下拉、播放器控件全部触摸操作。
- **BOOT 为辅助**：只在特定界面承担单一语义（开菜单、倒计时暂停、秒表计次）。
- **门控**：安全确认弹窗可见时，`ui_input` 与 `ButtonService` 都不发布事件，
  这段时间的按键与触摸归 CTAP2。CTAP2 侧在弹窗出现后必须先观察到一次「松开」
  才接受下一次按下，否则用户暂停音乐的那一下会静默确认一次登录。
- **路由**：`AppManager` 把事件先交给前台 App 的 `onEvent()`；App 返回 `true`
  表示已消费。未消费时执行默认导航（`namespace AppNames`）：

  | 事件 | 前台 App 未消费时的默认动作 |
  | :--- | :--- |
  | `EVENT_KEY_BOOT_UP`（短按） | 在 `home` → 切到 `menu`；在别处 → 切到 `home` |
  | `EVENT_KEY_BOOT_LONG`（≥800 ms） | 不在 `home` → 切到 `home`，并吞掉随后的 `BOOT_UP`；`ring` 响铃中忽略（响铃界面是模态的） |
  | `EVENT_UI_SWIPE_DOWN` | 不在 `control` → 切到 `control`（控制中心） |
  | `EVENT_UI_SWIPE_RIGHT` | 不在 `home` → 切到 `home`；带水平拖动的界面自己消费 |
  | `EVENT_UI_TOUCH_LONG_PRESS` | 什么也不做（转发给前台 App，用于进入编辑） |

  BOOT 的 App 语义绑在**松开**而不是按下，长按是全局的「回主界面」。
  这条逃逸路径来自实机验证：倒计时把 BOOT 短按全部消费掉之后，用户没有任何
  办法离开该界面，只能断电。右滑手势是第二条退路（原设计是上滑，因与滚轮和
  列表的纵向拖动冲突改成了右滑）；所有「点击进入编辑」也统一改成长按 2 秒。

  路由只按**名称约定**查已注册的 App（`home` / `menu` / `control`），
  `AppManager` 不 include 任何具体 App 的头文件。名称未注册时只打一条警告。
- **切换**：App 在自己的事件回调里必须用 `AppManager::requestSwitchTo()`，
  它在下一帧、没有任何 App 代码在栈上时才真正执行 destroy/init。
  直接 `switchToApp()` 等于在自己的调用栈上删掉自己。

## 时间

- PCF85063A 走 I2C，24 小时制。组件的 `get_time_date()` 会掩掉秒寄存器 bit7，
  所以驱动单独读原始寄存器判断 OS（掉电）标志（`pcf85063_read_time_checked()`）。
- OS=1 或字段越界时，时间不可信：界面显示「未校准」，不显示一个看似正常的时间。
- 首次设时：触摸时钟 → 年/月/日/时/分调整。设置后写回芯片并清除 OS。
- 时间由前台 App 在自己的 `update()` 里每秒读一次 RTC，值没变就不重绘。
  `EVENT_RTC_TICK` 目前**没有发布者**，保留宏是为了将来做统一节拍服务，
  不要假装它已经在工作。

## UI 绘制契约

App 通过 `components/services/include/services/ui_draw.h` 画界面，永远不包含
`lvgl.h`、不调用 `lv_*`。可用原语只有四种：

| 原语 | 用途 |
| :--- | :--- |
| `ui_draw_rect()` | 填充矩形、圆角矩形、圆（`radius ≥ h/2` 且 `w == h`） |
| `ui_draw_text()` | 文本，四档字号（14/24/28/48），左/中/右对齐 |
| `ui_draw_create_layer()` | 16 位 PSRAM 像素层，供逐像素动画 |
| `ui_draw_reset()` | 清空画布（重建界面时先调用） |

原语是**保留模式**的：每次调用创建一个真实对象。因此：

- 静态内容在 `init()` 里建一次；状态变化时 `ui_draw_reset()` 后整体重建。
- 每帧都变的数字用 `ui_draw_text_update()` 就地改文本，不重建。
- 逐像素动画（如图像、渐变背景）：建一块全屏像素层，写 RGB565 缓冲区后
  `ui_draw_layer_flush()`；像素层在 PSRAM，不占内部 RAM。
- `App::update()` / `draw()` 每帧都被调用，**不要在里面无条件创建对象**。

所有原语只能在主任务调用（`ui_service_update()` → `AppManager::update()` 路径）。

### 关于重力尘埃（已移除）

时钟主页最初实现过一层重力尘埃动画（IMU 投影驱动、软光斑叠加、全屏像素层）。
实机验收时确认该效果不需要，2026-11-20 已连同 `HomeApp` 里的像素层、粒子状态
与 `ImuService` 依赖一起删除，主页恢复为纯黑背景 + 居中时钟。

`ui_draw_create_layer()` 与 `ImuService` 都保留：前者仍是 App 做逐像素效果的
唯一通道，后者是 HAL 层的真实能力，只是目前没有前台 App 消费它。

## 音乐

- 存储：microSD，1-bit SDMMC，FAT，挂载点 `/sdcard`。扫描 `mp3` / `m4a`。
- 解码：minimp3（CC0）解 MP3。播放线程独立于 UI 主任务，通过队列/环形缓冲喂 I2S。
- M4A：解析 MP4 box（`ftyp`/`moov`/`mvhd`/`udta`/`meta`/`ilst`），取曲名、歌手、专辑、
  时长、音轨号；`mdat` 不碰。列表可显示，播放时明确提示不支持。
- 索引：有界数组（默认 2000 条）放 PSRAM，记录路径、标题、歌手、专辑、时长。
  扫描在独立任务进行，UI 显示进度，不阻塞主循环。
- 筛选：按歌手、专辑、文件夹。播放模式：顺序、随机、单曲循环。
- 音量走 `audio_hal_set_volume()`；采样率变化时重配 I2S 与 codec。

## 服务与事件

事件（`components/event_bus/include/event_bus.h`）：

| 事件 | 值 | 载荷 |
| :--- | ---: | :--- |
| `EVENT_KEY_BOOT_DOWN` | `0x0011` | 无 |
| `EVENT_KEY_BOOT_UP` | `0x0012` | 无 |
| `EVENT_KEY_BOOT_LONG` | `0x0013` | 无 |
| `EVENT_UI_SWIPE_DOWN` | `0x0040` | 无 |
| `EVENT_UI_SWIPE_UP` | `0x0041` | 已停用（编号留空，改为 `0x0045` 右滑） |
| `EVENT_UI_TOUCH_DOWN` | `0x0042` | `ui_touch_payload_t`（`services/ui_events.h`） |
| `EVENT_UI_TOUCH_MOVE` | `0x0043` | 同上，坐标变化才发 |
| `EVENT_UI_TOUCH_UP` | `0x0044` | 同上，坐标为抬起点 |
| `EVENT_UI_SWIPE_RIGHT` | `0x0045` | 无（返回主界面） |
| `EVENT_UI_TOUCH_LONG_PRESS` | `0x0046` | `ui_touch_payload_t`；发出后本次 `TOUCH_UP` 不再发 |

职责边界：

- `UIService` 是唯一碰 LVGL 的组件；`ui_draw.[ch]` 是 App 与 LVGL 之间的唯一桥。
- `ButtonService` 独占 BOOT 的 UI 语义轮询；CTAP2 仍直接读 GPIO（它需要精确的
  按下/松开边沿与超时）。
- `SettingsService` 用 NVS 命名空间 `settings` 持久化亮度、音量等。
  **任何情况下都不在这里 `nvs_flash_erase()`**。
- 服务之间只通过 `event_bus` 通信，不互相 include 头文件；纯数据契约放在
  单独的头文件里（如 `ui_events.h`）。

## 分支与合并顺序

1. `feat/foundation-hal-and-ui` —— 引脚、RTC/IMU/音频/PMIC/SD 真驱动、绘制原语、
   输入与事件路由、设置。（已完成）
2. `feat/clock-home` —— 时钟、主界面、菜单、设时（尘埃动画后来移除）。
3. `feat/control-center` —— 下拉面板、亮度/音量/电量。
4. `feat/timers` —— 倒计时、秒表、闹钟（共用计时引擎）。
5. `feat/audio-player` —— SD 索引、MP3 播放、M4A 元数据、播放器 UI。

每条功能分支只新增自己的 App 与所需模块，注册点各加一行；合并冲突由主代理解决。
