# AMOLED 显示与安全确认弹窗 —— 设计

| | |
| :--- | :--- |
| 日期 | 2026-10-03 |
| 分支 | `feat/fido2-authenticator` |
| 硬件 | Waveshare ESP32-S3-Touch-AMOLED-1.8（ESP32-S3R8 / 8MB PSRAM / 16MB flash） |
| 状态 | 已实施（2026-10-25，PR #13 / #14 / #15） |

> **阅读前须知**：这是一份**2026-10-03 的历史设计文档**，第 2 节对当时代码库的描述
> （驱动全是桩、I2C 总线从未创建、LVGL 未引入）记录的是**当时**的事实，故意保留不改。
> 想看现在实现成什么样，以 `README.md` 与 `CLAUDE.md` 为准。几处名词已与代码不一致：
> 面板驱动当时假定为 `amoled_sh8601`，实测是 **CO5300**（现为 `amoled_panel.c`）。
>
> 阶段 0/1/2/3 均已验收完成；触摸驱动后来单独做了（PR #14），
> 因此第 11 节「本次不实现触摸」的约束已过期，但**决定槽**那条接缝按设计保留了下来。

---

## 1. 目标

让设备有一块能显示安全提示的屏幕，并在用户到场确认时把**谁在请求什么**摆到用户眼前：

- 屏上弹出确认框：操作类型（注册 / 登录）、rpId、用户名、倒计时、操作提示。
- 确认动作**仍由板上 BOOT 键完成**：短按确认 / 长按 3 秒拒绝 / 超时。
- 引入 LVGL 作为图形引擎；LCD 驱动自己实现，不使用 vendor BSP。

本设计要保住的核心安全性质是 **「你看到的 = 你签的」**。第 7 节关于 rpId 处理的全部约束都从这一条推出来。

### 1.1 非目标

- **触摸确认**。触摸后期要加，但本次不实现、不引入触摸驱动组件、不占用触摸引脚。第 11 节记录为此预留的接缝。
- **三个业务 App 的界面**（ClockApp / AIClientApp / LinuxMonitorApp）。它们保持现状。
- **音频、IMU、SD 卡**。`es8311.c`、`imu_hal.h`、`storage_hal.h` 都不在本次范围内。
- **主密钥加固（MKEK）**。那是独立的子系统、有独立的不可逆决策（eFuse 烧写），另写一份 spec。
- **屏幕常亮 / 休眠 / 背光自动调节**。

---

## 2. 现状：为什么这不是「加个弹窗」

`components/drivers/` 下的每一个驱动都是桩：`amoled_sh8601.c` 只打日志，`axp2101.c` 的 `set_power_rail()` 直接 `return ESP_OK` 什么都不做。`board.c` 声明了 I2C 总线配置结构体，但**从未调用 `i2c_new_master_bus()`**，`s_i2c_bus_handle` 是个死变量。`lvgl_adapter.c` 是桩，LVGL 没有被 vendor 进来。`main/services.cpp` 里的 `ui_service_*` 全部只打日志。

| 组件 | 现在 | 本次要变成 |
| :--- | :--- | :--- |
| `components/board/board.c` | 不创建 I2C 总线 | 真正创建，并提供 `board_i2c_bus()` 访问器 |
| `components/board/include/board_config.h` | 引脚表与实机不符 | 按**实测结果**修正，并注明是测出来的 |
| `components/drivers/tca9554.{c,h}` | 不存在 | 新增：通用 I2C I/O 扩展器驱动 |
| `components/drivers/axp2101.c` | 桩 | 真实现（最小集：芯片应答 + 面板电源轨） |
| `components/drivers/amoled_sh8601.c` | 桩 | 真实现（QSPI 面板驱动） |
| `components/third_party/lvgl_adapter.c` | 桩 | 真实现（LVGL 显示驱动 + 刷屏回调） |
| `components/services/services.cpp` 的 `ui_service_*` | 只打日志 | 真正驱动 LVGL；安全弹窗落地 |
| `components/ctap2/include/ctap2/ctap2_env.h` | UP 回调只收 `timeout_ms` | 改收请求结构体（含 rpId、op、用户名） |
| `main/main.cpp` | 开机跑假路径自测 | 移除假路径（见第 10 节） |

另外，`board_config.h` 里 I2S 的引脚（BCLK 9 / LRCK 10 / DOUT 11 / DIN 12）与 LCD 引脚（CS 9 / PCLK 10 / D0–D3 11–14）**在同一个文件里自相矛盾**——两组不可能同时成立。本次只修 LCD 与 I2C，I2S 那组记在待办里，因为音频不在范围内。

---

## 3. 硬件事实与待实测项

以下引脚来自 vendor 资料与社区实测笔记，**视为待验证的假设，不作为依据**。本项目已经因为照抄一张错误的引脚表白跑过一轮（见仓库既有教训），因此：

> **第 0 步在板上实测，实测结果写进 `board_config.h` 的注释，并注明是测出来的。**

| 信号 | 仓库当前值 | 资料值（待实测） |
| :--- | :--- | :--- |
| I2C SDA | GPIO3 | GPIO15 |
| I2C SCL | GPIO4 | GPIO14 |
| LCD CS | GPIO9 | GPIO12 |
| LCD SCLK | GPIO10 | GPIO11 |
| LCD D0–D3 | GPIO11 / 12 / 13 / 14 | GPIO4 / 5 / 6 / 7 |
| LCD RST | GPIO21 | **不在 ESP32 上**，挂在 TCA9554 扩展器 |
| TE | — | GPIO13（**任何情况下都不要配置**） |
| 触摸 INT | 文件里写作 `BOARD_PMIC_IRQ_PIN 21` | 资料称也是 21，**两者必有一错，实测** |

**两个硬件版本**，本次必须判定：

| 版本 | 面板控制器 | 触摸控制器 | 判定方法 |
| :--- | :--- | :--- | :--- |
| V1 | SH8601 | FT3168（I2C `0x38`） | — |
| V2 | CO5300 | CST820（I2C `0x15`） | 扫到 `0x15` 即 V2 |

V1/V2 同时决定**面板驱动**和**后期触摸驱动**，所以第 0 步的探测一次定两件事。V2 还需要 `esp_lcd_panel_set_gap(panel, 0x10, 0)`（16px x 方向偏移）。

预期在 I2C 总线上出现的设备：AXP2101 `0x34`、PCF85063 `0x51`、ES8311 `0x18`、TCA9554 `0x20`、QMI8658 IMU（`0x6A`/`0x6B`）、以及触摸控制器。

---

## 4. 分层落点

遵守 CLAUDE.md 的硬约束 `App → Service → HAL → Driver → Board`：

| 放哪 | 什么 |
| :--- | :--- |
| `components/board/` | 修正后的引脚定义；I2C 总线的创建与 `board_i2c_bus()` 访问器 |
| `components/drivers/tca9554.{c,h}` | I/O 扩展器（新增） |
| `components/drivers/axp2101.{c,h}` | PMIC（桩 → 真） |
| `components/drivers/amoled_sh8601.{c,h}` | 面板驱动（桩 → 真） |
| `components/hal_layer/display_hal.{c,h}` | 接口不变，实现转真 |
| `components/third_party/lvgl_adapter.{c,h}` | **唯一**允许出现 `lv_*` 的地方 |
| `components/services/`（UIService） | 弹窗的呈现层；对外接口不碰 `lv_*`。SecurityService 整体删除（见第 10 节） |
| `main/ctap2_glue.c` | 组装点：UP 回调、BOOT 键时序、rpId 净化的调用、弹窗的发起与撤销 |

`display_hal_flush(area, color_map)` 这个接口形状正好就是 LVGL 刷屏回调需要的形状，**保持不变**。

第三方面板组件通过托管组件引入（`esp_lcd_sh8601` 或 `esp_lcd_co5300`，视 V1/V2 而定），包在我们自己的 driver 里，遵循「vendor 源码不改，用 adapter 包」的既有约定。

---

## 5. 显示通路

### 5.1 三个「全部返回 ESP_OK 但屏幕是黑的」的坑

这三条必须在设计里就处理掉，不能等出问题再查，因为它们的共同点是**不报错**。

1. **面板复位在 TCA9554 扩展器上，不在 ESP32 引脚上。** 不通过扩展器给复位脉冲，面板永远不亮。社区笔记：两次 50 ms 脉冲比一次 20 ms 可靠。
2. **QSPI 命令必须套在 `0x02` 写操作码下**：`(0x02 << 24) | (cmd << 8)`。裸发命令字节（如亮度 `0x51`）静默无效。
3. **GPIO13 是 TE，任何情况下都不要配置成别的功能。** 仓库目前把 GPIO13 当 LCD D3 用，正是这条的反面。

### 5.2 其它约束

- **面板 IO 不是线程安全的**：命令不能与在飞的 DMA 相争。所有面板命令走同一条刷屏路径。
- **绘制窗口必须 2px 对齐**，奇数 x/y/w/h 会被拒。
- **SPI 时钟**从 40 MHz 起（托管组件默认值），实测帧率不够再往 80 MHz 调；上调后若出现花屏则退回 40 并在注释里记录实测结果。
- **LVGL 绘制缓冲**放内部 SRAM（不要把热点像素放 PSRAM）：双缓冲，各 `368 × 40 × 2` 字节 ≈ 29 KB。
- **上电时序**：AXP2101 确认应答 → 面板电源轨使能 → TCA9554 复位脉冲 → 面板初始化命令 → 亮度。

### 5.3 TCA9554 驱动要做成通用扩展器

不做成「面板复位专用」。理由：后期触摸的复位很可能也挂在这颗扩展器上，通用的写法不要额外的钱，专用的以后要重写。

接口：`tca9554_init()`、`tca9554_write_pin(pin, level)`、`tca9554_read_pins()`。全部检查并向上传播 `esp_err_t`。

### 5.4 字体

弹窗提示语用中文。LVGL 自带字体只有拉丁字母，全量中文字库数 MB——不必要。方案是**只生成本 UI 用到的那几十个汉字的子集字体**，体积几 KB。

代价：以后改提示文案要重新生成字体。这个代价在实现计划里要写成一条明确的步骤，否则下次改文案的人会困惑于「字怎么变成方框了」。

rpId 与用户名是 ASCII，用 LVGL 自带拉丁字体即可。

---

## 6. 必须改的对外接口

`ctap2_env.h` 的用户到场回调目前只有 `timeout_ms`，**屏幕上没有东西可显示**。改为收请求结构体：

```c
typedef enum {
    CTAP2_UP_OP_MAKE_CREDENTIAL = 0,  /* 注册新凭据 */
    CTAP2_UP_OP_GET_ASSERTION,        /* 登录签名 */
} ctap2_up_op_t;

typedef struct {
    ctap2_up_op_t  op;
    const uint8_t *rp_id;        /* 不保证 NUL 结尾 */
    size_t         rp_id_len;
    const uint8_t *user_name;    /* 可为 NULL */
    size_t         user_name_len;
    uint32_t       timeout_ms;
} ctap2_up_request_t;

typedef ctap2_up_result_t (*ctap2_user_presence_fn)(const ctap2_up_request_t *req);
```

三条约束：

1. **传长度，不传 C 字符串。** CBOR 来的字节既不保证 NUL 结尾，也不保证是合法 UTF-8；当 C 字符串用就是越界读。
2. **指针只在回调返回前有效**，注释里写死；集成方要保留必须自己拷贝。
3. **必须传 `op`。** 注册和登录对用户是不同的风险——「我要给这个站点造一把新钥匙」与「我要用已有钥匙给这个站点签名」，用户该有的警惕程度不同。只显示 rpId 会把这个区别抹掉。

调用点两处：`components/ctap2/ctap2_core.c:691`（MakeCredential）与 `:1156`（GetAssertion），各自填入 `p.rp_id` / `p.rp_id_len` 与对应 op。

「未注入回调即拒绝」的既有行为**保持不变**（`CTAP2_ERR_OPERATION_DENIED`）：忘记注入回调的构建必须是不可用的，而不是无声不安全的。

---

## 7. 弹窗设计

### 7.1 线程纪律

UP 回调跑在 `ctap_worker_task` 上；LVGL 不是线程安全的，`lv_*` 只能在调用 `lv_timer_handler()` 的那个任务上出现。若 UP 回调直接调用内部碰 `lv_*` 的函数，就是跨任务调 LVGL——症状是随机崩溃或花屏，难以复现。

> **纪律：UIService 的事件回调与对外接口一律不碰 `lv_*`；所有 `lv_*` 只出现在 `ui_service_update()` 里（主任务，10 ms 一拍）。**

```
ctap_worker_task                    main task (10ms)
────────────────                    ────────────────
UP 回调
  ├─ 净化 rpId（第 7.3 节）
  ├─ 填请求槽（互斥保护）──────────┐
  ├─ 置「待显示」标志 ─────────────┤
  │                                ui_service_update()
  │                                   ├─ 见标志 → 建弹窗（lv_*）
  │                                   └─ 见销毁标志 → 拆弹窗（lv_*）
  └─ 等结果 ←──── 决定槽 ────────（今天 BOOT 键时序写，将来触摸按钮写）
```

`show` / `dismiss` 只置标志；「建」和「拆」这两个碰 `lv_*` 的动作全在 `ui_service_update()` 里发生。

### 7.2 显示失败不得让确认流程失效

- 屏幕起不来时，UP 仍照常靠 BOOT 键完成。屏幕是**附加**保证，不是在场检查本身。日志里明确报「屏不可用，已降级为纯按键确认」。
- **任何情况下都不存在「自动确认」**，这条不受显示状态影响。

### 7.3 rpId 的处理

「你看到的 = 你签的」是这块屏幕存在的全部意义。显示层若能被 rpId 里的字节骗过，该性质归零。具体攻击形状：

- `"evil.com\x00github.com"` —— 当 C 字符串渲染时显示 `evil.com`，实际参与签名的是别的字节。**显示的和使用的不是同一个串。**
- 带 bidi 控制符（U+202E 等）的串，在支持双向文本的渲染器里显示顺序与字节顺序不一致。
- 同形字钓鱼（西里尔 `а` 冒充拉丁 `a`）防不住，但至少不该由我们放大。

净化在**跨进 UI 之前**完成，不在 LVGL 里做。

**策略（双保险）**：

1. **协议层严格拒绝**：rpId 只允许 LDH 字符集（`A-Z`、`a-z`、`0-9`、`-`、`.`）。集合外的字节 → 返回 `CTAP2_ERR_INVALID_CBOR (0x12)` 给平台。

   选这个码的理由：CTAP2 对它的定义是「CBOR 结构非法，或结构合法但取值非法」，本题属后者；仓库已定义该常量（`components/ctap2/include/ctap2/ctap2.h:64`），响应码集合无需扩张。**注意**：CTAP2 规范并不要求认证器校验 rpId 的域名合法性——这是本设计主动加的约束，正因如此它有互操作风险（第 9 节）。策略做成一个具名常量，将来放宽带只改一处。
2. **显示端仍然净化一遍**：集合外字节替换为可见的 `?`（**不静默丢弃、不静默截断**），并加一行警示。控制字符、`\x00`、非 ASCII 一律进不了显示串。
3. **长度显式设上限**，超出部分以省略号收尾，且**截断必须看得见**。
4. 净化函数放在 `components/ctap2/`，**带 host 单测**（仓库已有 `components/ctap2/host_test/` 基础设施），不散在 UI 代码里。

一句话理由：**rpId 是攻击者可控的串，而我们要拿它给用户做安全判断。任何攻击者可控的串在进入「给人做判断」的路径之前，必须先被约束成我们完全理解的形状。**

### 7.4 弹窗内容

```
┌─────────────────────────┐
│   注册新凭据             │  ← op，注册/登录必须区分
│                          │
│   webauthn.io            │  ← rpId，最大最显眼
│   用户: alice            │  ← 有才显示
│   ▓▓▓▓▓▓░░░░  12s        │  ← 超时倒计时
│ 短按确认 · 长按3秒拒绝    │
└─────────────────────────┘
```

**不显示**：签名内容、credential ID、算法、signCount。用户看不懂的信息只会稀释真正重要的信息。

### 7.5 空闲画面

没有任何请求时，屏幕显示一个最小的就绪指示：设备名 + 「就绪」字样 + 一次开机可见的点亮。

这条不是一个额外的功能，它直接对应一个已提出的需求：**设备通电与否必须能从屏幕上判断出来**。在此之前，`run_phase6_app_rotation_test()` 被删掉后没有任何 App 处于前台，屏幕会是纯黑——黑屏和「没开机」「死机了」三者无从区分。

不做：时钟、电量、动画等。这些属于业务 App，不在本次范围。

### 7.6 UIService 的弹窗接口

接口按 7.1 的纪律设计：**所有这些函数都不碰 `lv_*`，可以从任意任务调用。**

```c
/* 操作类型。刻意不复用 ctap2 的枚举：services 不得包含 ctap2 的头文件，
   转换由组装点 main/ctap2_glue.c 负责。 */
typedef enum {
    UI_SECURITY_OP_MAKE_CREDENTIAL = 0,
    UI_SECURITY_OP_GET_ASSERTION,
} ui_security_op_t;

typedef struct {
    ui_security_op_t op;
    char             rp_id[128];      /* 已净化：仅可打印 ASCII，NUL 结尾 */
    bool             rp_id_truncated; /* 截断必须可见（7.3 规则 3） */
    char             user_name[64];
    bool             has_user_name;
    uint32_t         timeout_ms;
} ui_security_prompt_t;

/* 请求显示 / 撤销。只置标志，真正的 lv_* 在 ui_service_update() 里发生。 */
esp_err_t ui_service_security_prompt_show(const ui_security_prompt_t *p);
esp_err_t ui_service_security_prompt_dismiss(void);

/* 决定槽（第 11 节第 1 条的接缝）：今天无人写入，将来由触摸按钮写入。 */
void                    ui_service_security_prompt_resolve(ui_security_decision_t d);
ui_security_decision_t  ui_service_security_prompt_take_decision(void);
```

`ui_service_security_prompt_take_decision()` 返回「尚无决定」时，等待循环继续靠 BOOT 键时序判断；返回确认/拒绝时立即返回对应结果。今天没有任何代码调用 `_resolve()`，因此该分支恒定不触发——**这是有意的接缝，不是死代码**，第 11 节说明了它为什么必须在本次就位。

`ui_service_show_security_modal(prompt_msg, timeout_ms)` 这个字符串版接口被上面这组取代（它承载不了结构化的 op / rpId / 用户名）。

---

## 8. 验收

HID 模式下没有串口控制台，可用观测手段：**屏幕本身**、CTAPHID 厂商日志命令 `0x40`（`ctaphid_client.py --log`）、`host_test/` 的两套客户端、真实浏览器、flash 里的 coredump 与日志镜像（`tools/read-ctaplog.sh`）。

### 8.1 分阶段

| 阶段 | 交付 | 验收标准 | 手段 |
| :--- | :--- | :--- | :--- |
| **0** | 探测固件（临时） | I2C 引脚实测确认；扫到 AXP2101 `0x34` / PCF85063 `0x51` / TCA9554 `0x20`；判定 V1 还是 V2；把「触摸 INT 是不是 21」测掉 | **串口模式**跑（`sdkconfig.defaults`，控制台是活的）。完成后探测代码删除 |
| **1** | TCA9554 + AXP2101 + 面板驱动 + 亮度 | ① 依次刷**红 → 绿 → 蓝 → 白 → 黑**，肉眼确认颜色**对**；② 亮度 0/50/100 有肉眼可见差别 | 肉眼 |
| **2** | LVGL 接入 | 屏上出现 LVGL 画的文字 + 色块；静态画面不闪；实测帧率 ≥ 30 fps | 肉眼 + LVGL perf |
| **3** | 安全弹窗 | 见 8.2 四条 | — |

阶段 1 的「红绿蓝」顺序是刻意的：**它能一次性验出 RGB565 字节序与 R/B 是否对调**。这是此类面板最经典的错法，且错了以后两边颜色对调、屏照样亮，不做这个顺序测试就会一直错下去。亮度测试验的是 `0x02` 帧是否套对——套错了亮度命令静默无效。

### 8.2 阶段 3 的四条独立验收

- **A. 净化函数 host 单测**：对抗性输入——`\x00` 夹带、bidi 控制符、超长串、非 ASCII、空串、仅含点、超长标签。
- **B. 协议层回归**：CTAPHID 全套（21 条错误路径 + MakeCredential ×2 + GetAssertion），确认接口改动未破坏协议。
- **C. 浏览器实测，且要看着屏幕**：webauthn.io 注册时屏幕必须显示 `webauthn.io` 且写着「注册新凭据」；登录时必须写「登录签名」。**这是唯一能真正验证「你看到的 = 你签的」的方法**，也是整个第 7 节的目的。
- **D. 降级路径**：故意注掉面板复位脉冲使显示初始化失败，确认 BOOT 键确认照常工作、浏览器流程照常完成。验的是 7.2 那条。
- **E. 空闲画面**：无请求时屏幕显示就绪指示（7.5），**不是黑屏**——黑屏与「没开机」「死机」无从区分，而这正是本次要解决的问题。

### 8.3 每次改动都要跑的回归

1. `ctaphid_client.py` 协议全套。
2. webauthn.io 注册 + 登录。

---

## 9. 风险

| 风险 | 对策 |
| :--- | :--- |
| **阶段 1 面板不亮**（最大不确定性，且没有「部分成功」） | 阶段 0 先把 I2C 与扩展器确认死，逐个消掉变量；失败时按 5.1 三个坑顺序排查——坑 1（扩展器复位）排第一，因为它不报错 |
| V2 板子的 16 px x 方向 offset | 表现为画面偏左或被裁 16 像素；阶段 2 出现即加 `esp_lcd_panel_set_gap` |
| V1/V2 判定错误 | 阶段 0 的探测结果写进 `board_config.h` 与 spec，留痕可回溯 |
| 引脚实测与资料不符 | 以实测为准；资料只用来缩小探测范围 |
| SPI 时钟上调后花屏 | 退回 40 MHz 并在注释记录实测结论 |
| 跨任务调用 LVGL | 7.1 的纪律 + code review 检查「`lv_*` 是否只出现在 `lvgl_adapter.c` 与 `ui_service_update()` 路径」 |
| 中文提示文案变更导致字体缺字 | 5.4 的字体生成步骤写进实现计划，作为改文案时的必做步骤 |
| **rpId 严格拒绝误伤真实站点**（7.3 的策略超出 CTAP2 规范要求） | 策略是具名常量，放宽只改一处；阶段 3 的浏览器实测（8.2 C）覆盖真实站点。若出现注册不上且日志显示 rpId 校验拒绝，第一件事是把策略放宽为「净化后显示」，而不是去查密码学 |

---

## 10. 必须在本次一并拆掉的东西

### 10.1 动因

`main/main.cpp` 会在**每次开机**执行两段自测：

- `run_phase5_fido2_test()` —— 调用 `pico_fido_adapter`（三重假实现），并向 EventBus 发布 `EVENT_KEY_PRESSED`。**接上真屏幕后，这会在每次开机时闪出一个假的安全弹窗。** 不拆掉，弹窗的可信度就是零。
- `run_phase6_app_rotation_test()` —— 每次开机轮转三个 App，接上真显示后表现为开机时屏幕无意义地闪烁。

### 10.2 处置（已定，不留中间态）

已代码核实调用关系：`security_fido2_make_credential` / `security_fido2_get_assertion` 的**唯一调用者**是 `main/main.cpp` 的 `run_phase5_fido2_test()`；`pico_fido_adapter` 的唯一使用者是 `SecurityService`。

| 删除 | 位置 |
| :--- | :--- |
| 两段开机自测 | `main/main.cpp`：两个函数及其调用 |
| 假 FIDO2 适配器 | `components/third_party/pico_fido_adapter.{h,cpp}` + `third_party/CMakeLists.txt` 中的编译项 |
| **SecurityService 整体** | `services/include/services/SecurityService.h`、`services.cpp` 中的实现、`services.h` 的导出、`services_init_all()` 中的 `security_init()` |
| `EVENT_SECURITY_CONFIRM` 事件 | `event_bus.h` 中的定义 + UIService 对它的订阅 |

**为什么连 SecurityService 一起删**：它今天只有两项职责——包装 `pico_fido_adapter`，以及订阅 `EVENT_KEY_PRESSED` 去关弹窗。而 `EVENT_KEY_PRESSED` 今天的唯一发布者就是那段要被删掉的自测（真实按键是 `ctap2_glue.c` 直接轮询 `button_hal_is_pressed()`，根本不走事件）。两项都随假路径消失，剩下的壳没有职责。

安全弹窗的呈现归 UIService，调用者是组装点 `main/ctap2_glue.c`（第 7.6 节）。`EVENT_KEY_PRESSED` 的 `#define` 保留——它是文档化的系统事件，第 11 节的触摸接缝可能会用到——但本次没有订阅者，实现计划里要确认它不再被误当作真实按键来源。

---

## 11. 为触摸预留的接缝（本次不实现）

触摸后期要加。以下三处接缝本次就要留好，不留的话后期是重写而不是增量：

1. **UP 的「决定」是接口，不是写死的 BOOT 轮询。** 做成一个共用结果槽（第 7.6 节的 `_resolve` / `_take_decision`）：BOOT 键时序今天靠轮询「按键」产生决定，触摸按钮以后直接写槽。此形状代码里已有先例——`ctaphid_cancel_requested()` 就是同一套路（主机取消从那里冒出来）。
2. **TCA9554 做成通用扩展器**（见 5.3），触摸复位可直接复用。
3. **`lvgl_adapter` 为 `lv_indev` 留位**：`lv_init()` 与显示驱动注册分开，将来加触摸是注册一个读回调的局部改动。
4. **不引入触摸驱动组件、不占用触摸引脚。**

---

## 12. 后续（本 spec 之外）

- **MKEK 加固**：独立 spec。核心决策是 eFuse 烧写（不可逆），需要单独讨论威胁模型与开发/发布两种模式的取舍。
- **触摸接入**：独立 spec。
- **I2S 引脚修正**：`board_config.h` 里 I2S 与 LCD 引脚自相矛盾，音频工作时必须先解决。
- **bring-up 脚手架重估**：`CONFIG_ESP_TASK_WDT_PANIC`、50 ms 日志镜像刷新率、主任务的 TWDT 订阅——屏幕可用后，这些是否保留重新定。
