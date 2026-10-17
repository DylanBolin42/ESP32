# 拆除假 FIDO2 路径 实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 删掉开机时运行的那套假 FIDO2 实现（`pico_fido_adapter` + `SecurityService` + 两段自测），使屏幕上不会再出现由假路径触发的东西，并让文档不再描述一条不存在的确认链路。

**Architecture:** 纯删除，不新增任何功能。真认证器路径（`components/ctap2/`、`main/ctap2_glue.c`）与它没有任何调用关系，本计划不触碰。删除顺序先让假路径停止运行（移除开机自测），再删除已成死代码的服务与适配器。

**Tech Stack:** ESP-IDF v5.5 / C / C++ / EventBus / CMake 组件注册

**Spec:** `docs/superpowers/specs/2026-10-03-amoled-security-prompt-design.md` 第 10 节（本文档的权威依据）

## Global Constraints

- 所有文档、日志字符串、代码注释一律用**简体中文**。
- 导出的 C 函数与 C++ 方法必须带中文 Doxygen 块，形状照 `CLAUDE.md`。
- 分层 `App → Service → HAL → Driver → Board`，不得跨层调用；服务间只能经 `event_bus` 通信。
- 引脚只允许出现在 `components/board/include/board_config.h`。
- **不得修改 vendored 第三方源码**；adapter 放 `components/third_party/`。
- 必须检查并向上传播 `esp_err_t`，不得静默吞掉总线错误。
- 驱动里不得有无限阻塞循环，必须带超时。
- 业务 App 不得 `#include "lvgl.h"` 或调用 `lv_*`。
- **本计划不修改 `components/ctap2/` 与 `components/mkek/` 的任何文件**——那是真的认证器路径。
- **保留 `EVENT_KEY_PRESSED` 的 `#define`**（spec §10 明确要求），但它此后没有发布者。
- **保留** `ui_service_show_security_modal()` / `ui_service_dismiss_security_modal()` 这两个公开接口——它们由后续的显示工作用结构化接口取代，不在本计划删除。

## Review Focus

1. **删除后仍残留引用** → 构建失败。每个任务都必须以 `idf.py build` 绿结束，不能靠"应该没问题"。
2. **移除 `run_phase6_app_rotation_test()` 后没有前台 App** → `AppManager::update()` 必须是无害空转，不能空指针解引用。已核实 `components/app_framework/AppManager.cpp:47` 有 `if (m_active_app && ...)` 保护；执行者仍须在报告中确认。
3. **`EVENT_KEY_PRESSED` 从此没有发布者** → 不得有任何文档或日志继续暗示它来自真实按键。真实按键由 `main/ctap2_glue.c` 直接轮询 `button_hal_is_pressed()`，与事件总线无关。
4. **假路径与真路径混淆** → `main/ctap2_glue.c` 与 `components/ctap2/` 必须零改动。这是本计划最容易被误伤的边界。
5. **文档继续描述已删的确认链路** → README 的事件表与序列图、`CLAUDE.md` 的"service 间通信范例"、`UIService.h` 的订阅说明都声称存在一条 SecurityService ↔ UIService 的链路；删除后必须同步。

---

### Task 1: 移除 `main.cpp` 的两段开机自测

**Files:**
- Modify: `main/main.cpp`（删除 `run_phase5_fido2_test`、`run_phase6_app_rotation_test` 及其调用）

**Interfaces:**
- Consumes: 无
- Produces: `app_main()` 的启动序列不再调用这两段自测；`app_main` 签名与其余启动步骤不变。

- [ ] **Step 1: 基线确认（记录删除前的事实）**

```bash
grep -n 'run_phase5_fido2_test\|run_phase6_app_rotation_test' main/main.cpp
grep -rn 'run_phase5_fido2_test\|run_phase6_app_rotation_test' --include="*.c" --include="*.cpp" --include="*.h" .
```

预期：两个函数在 `main/main.cpp:38`、`:72` 定义，在 `:126`、`:129` 调用；除 `main/main.cpp` 外无其他引用。若出现其他引用，停止并在报告中说明。

- [ ] **Step 2: 删除两个函数及其 Doxygen 块**

删除 `main/main.cpp` 中从 `/** @brief Phase 5 SecurityService & pico-fido2 解耦集成测试 */` 起、到 `run_phase6_app_rotation_test()` 的闭合 `}` 为止的整段（含两个 Doxygen 块与两个函数）。删完后，`extern` 声明块之后应直接是 `/** @brief 系统主入口 */`。

**精确锚点**：删除区间以 `/**\n * @brief Phase 5 SecurityService & pico-fido2 解耦集成测试\n */` 开始，以紧随 `AppManager::getInstance().switchToApp("ClockApp");` 之后最近的 `}` 结束。

- [ ] **Step 3: 删除两处调用**

删除：

```c
    // 执行 Phase 5 安全验证
    run_phase5_fido2_test();

    // 执行 Phase 6 App 调度与画布生命周期轮转测试
    run_phase6_app_rotation_test();
```

保留其上下：`notification_service_post(...)` 与 `ctap2_glue_init()` 之间的注释。

- [ ] **Step 4: 验证符号已消失、无前台 App 时不会崩、且构建通过**

```bash
grep -n 'run_phase5_fido2_test\|run_phase6_app_rotation_test' main/main.cpp
```

预期：无输出（exit 1）。

```bash
sed -n '46,51p' components/app_framework/AppManager.cpp
```

预期：能看到 `if (m_active_app && m_active_app->getState() == AppState::RUNNING)`——没有前台 App 时 `update()` 是空转，不会解引用空指针。若这一行不在了，停止并报告。

```bash
. $IDF_PATH/export.sh
idf.py build
```

预期：`Project build complete. To flash, run:`。

- [ ] **Step 5: 跑两套宿主测试（确认未被牵连）**

```bash
bash components/mkek/host_test/run.sh
bash components/ctap2/host_test/run.sh
```

预期：`通过 17，失败 0`；`36 项检查` / `全部通过`。

- [ ] **Step 6: 提交**

```bash
git add main/main.cpp
git commit -m "refactor: remove the fake FIDO2 boot self-tests"
```

提交正文用中文说明：这两段自测每次开机调用假适配器并发布 `EVENT_KEY_PRESSED`，接上真屏幕后会闪出假的安全弹窗；删除后由 `main/ctap2_glue.c` 的真路径负责用户到场。

---

### Task 2: 移除假适配器、`SecurityService` 与 `EVENT_SECURITY_CONFIRM`

**Files:**
- Delete: `components/third_party/pico_fido_adapter.cpp`
- Delete: `components/third_party/include/pico_fido_adapter.h`
- Delete: `components/services/include/services/SecurityService.h`
- Modify: `components/third_party/CMakeLists.txt`
- Modify: `components/services/include/services/services.h`
- Modify: `components/services/services.cpp`
- Modify: `components/event_bus/include/event_bus.h`

**Interfaces:**
- Consumes: Task 1 已删除两段自测，`security_fido2_*` 与 `fido2_*` 类型在此刻已无调用者。
- Produces: `services_init_all()` 签名不变，但不再调用 `security_init()`；`UIService` 仍只订阅 `EVENT_NOTIFICATION_POSTED`；`ui_service_show_security_modal()` / `ui_service_dismiss_security_modal()` 保留且从此无调用者。

- [ ] **Step 1: 基线确认（记录删除前的引用面）**

```bash
grep -rn 'pico_fido_adapter\|SecurityService\|security_fido2_\|security_confirm\|security_init\|security_sign\|security_reset\|EVENT_SECURITY_CONFIRM' --include="*.c" --include="*.cpp" --include="*.h" .
```

预期：只出现在 `third_party/pico_fido_adapter.*`、`services/SecurityService.h`、`services/{services.h,services.cpp}`、`event_bus.h`。若出现 `ctap2/` 或 `main/ctap2_glue.c` 的引用，**立即停止**——那说明边界判断有误。

- [ ] **Step 2: 删除三个文件**

```bash
git rm components/third_party/pico_fido_adapter.cpp \
       components/third_party/include/pico_fido_adapter.h \
       components/services/include/services/SecurityService.h
```

- [ ] **Step 3: `components/third_party/CMakeLists.txt` —— 只保留 LVGL 适配器**

整文件改为：

```cmake
idf_component_register(
    SRCS "lvgl_adapter.c"
    INCLUDE_DIRS "include"
    REQUIRES hal_layer board
)
```

`REQUIRES` 不变：`lvgl_adapter.c` 仍需要 `board_config.h` 与 `display_hal`。

- [ ] **Step 4: `components/services/include/services/services.h` —— 移除导出**

删除这一行：

```c
#include "services/SecurityService.h"
```

其余 include 与 `services_init_all()` 声明保持不变。

- [ ] **Step 5: `components/event_bus/include/event_bus.h` —— 移除事件定义**

删除这一行：

```c
#define EVENT_SECURITY_CONFIRM          0x0100  /**< 安全操作 (FIDO2/认证) 请求人机交互确认事件 */
```

**保留** `EVENT_KEY_PRESSED` 那一行不动（spec §10）。

- [ ] **Step 6: `components/services/services.cpp` —— 删除 SecurityService 实现**

按顺序做六处删除：

1. 删除 include：
```c
#include "services/SecurityService.h"
```
```c
#include "pico_fido_adapter.h"
```

2. 删除状态变量 `s_security_confirm_pending`，**保留** `s_security_modal_visible`：
```c
static bool s_security_confirm_pending = false;
```
删除后该区只剩：
```c
static bool s_security_modal_visible   = false;
```

3. 删除整个「SecurityService 实现」段落——从分隔注释 `/* ... SecurityService 实现 ... */` 起，到 `security_reset()` 的闭合 `}` 为止（含 `security_key_event_callback`、`security_init`、`security_confirm`、`security_fido2_make_credential`、`security_fido2_get_assertion`、`security_sign`、`security_reset`）。删除后「UIService 实现」的分隔注释应直接接在状态变量区之后。

4. 删除 UIService 的事件回调 `ui_on_security_confirm_event`（含其 Doxygen 块）。**保留** `ui_on_notification_event`。

5. 删除 `ui_service_init()` 里这两行：
```c
    // 通过 EventBus 订阅安全确认请求事件
    event_bus_subscribe(EVENT_SECURITY_CONFIRM, ui_on_security_confirm_event, NULL);
```

6. 删除 `services_init_all()` 里的这一行：
```c
    if (security_init()            != ESP_OK) { ESP_LOGE(TAG, "SecurityService init failed"); return ESP_FAIL; }
```

- [ ] **Step 7: 验证符号全部消失**

```bash
grep -rn 'pico_fido_adapter\|SecurityService\|security_fido2_\|security_confirm\|security_init\|security_sign\|security_reset\|EVENT_SECURITY_CONFIRM\|fido2_credential_t\|fido2_assertion_t\|FIDO2_CHALLENGE_MAX_LEN' --include="*.c" --include="*.cpp" --include="*.h" .
```

预期：无输出（exit 1）。此时 `.md` 文档里可能仍有残留，由 Task 3 处理。

- [ ] **Step 8: 构建与宿主测试，并确认真路径零改动**

```bash
. $IDF_PATH/export.sh
idf.py build
bash components/mkek/host_test/run.sh
bash components/ctap2/host_test/run.sh
```

预期：构建成功；宿主测试 `17/0` 与 `36/36`。

```bash
git diff --stat
```

预期：只出现 `components/event_bus/`、`components/services/`、`components/third_party/` 下的文件；**不得出现 `components/ctap2/` 或 `components/mkek/` 下的任何路径**。若有，说明误伤了真实的认证器路径，必须回退。

- [ ] **Step 9: 提交**

```bash
git add -A
git commit -m "refactor: remove the fake FIDO2 adapter and SecurityService"
```

提交正文用中文说明：`pico_fido_adapter` 从来不是对某个 vendored 库的适配层，仓库里没有 `pico_fido` 源码，它自身就是一套占位实现；`SecurityService` 的两项职责（包装它、订阅 `EVENT_KEY_PRESSED` 关弹窗）随假路径一起消失，剩下的是空壳。真认证器在 `components/ctap2/`，与本删除无关。

---

### Task 3: 文档对齐

**Files:**
- Modify: `README.md`（第 2 节事件表与序列图）
- Modify: `CLAUDE.md`（服务间通信范例）
- Modify: `components/services/include/services/UIService.h`（订阅说明）
- Modify: `components/third_party/README.md`（当前状态）
- Modify: `main/main.cpp`（文件头注释）
- Modify: `components/services/services.cpp`（文件头注释）
- Modify: `components/ctap2/include/ctap2/ctap2.h`（**只改一行注释**——见 Step 7；这是对“不修改 `components/ctap2/`”的一处刻意例外，已由控制器裁决）

**Interfaces:**
- Consumes: Task 2 已删除事件与服务。
- Produces: 无代码接口变化。

- [ ] **Step 1: `README.md` 事件表**

删除这一行：

```markdown
| `EVENT_SECURITY_CONFIRM` | `0x0100` | FIDO2 / 安全验证二次确认请求 | `security_confirm_req_t` (`SecurityService`) |
```

把 `EVENT_KEY_PRESSED` 那一行改为（保留事件，但说清它没有发布者）：

```markdown
| `EVENT_KEY_PRESSED` | `0x0010` | 物理按键 (BOOT / Power) 按下 | 无载荷。**保留定义，当前无发布者**：真实按键由 `main/ctap2_glue.c` 直接轮询 `button_hal_is_pressed()`，不走事件总线 |
```

- [ ] **Step 2: `README.md` 序列图**

把现有的「解耦交互解构（以 FIDO2 人机验证为例）」整段（标题 + ```text 代码块）替换为：

````markdown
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
````

- [ ] **Step 3: `CLAUDE.md` 的服务间通信范例**

把这一句里的范例替换掉：

原文：
```markdown
- **No direct module-to-module calls**: services communicate only through `event_bus` (pub/sub), never by including each other's headers. `SecurityService` and `UIService` are the canonical example (see the sequence diagram in `README.md`).
```

改为：
```markdown
- **No direct module-to-module calls**: services communicate only through `event_bus` (pub/sub), never by including each other's headers. `NotificationService` publishing `EVENT_NOTIFICATION_POSTED` and `UIService` subscribing to it is the canonical example (see the sequence diagram in `README.md`).
```

- [ ] **Step 4: `components/services/include/services/UIService.h` 三处**

1. 文件头 `@note` 列表里删除 `EVENT_SECURITY_CONFIRM` 那一行，只留 `EVENT_NOTIFICATION_POSTED`。

2. `ui_service_init()` 的说明里，把“向 EventBus 订阅 EVENT_SECURITY_CONFIRM 与 EVENT_NOTIFICATION_POSTED 事件”改为“向 EventBus 订阅 EVENT_NOTIFICATION_POSTED 事件”。

3. `ui_service_show_security_modal()` 的说明里删除这一句：
```c
 *             订阅 EVENT_KEY_PRESSED 后自动关闭弹窗。
```
替换为：
```c
 *             关闭弹窗由调用方通过 ui_service_dismiss_security_modal() 完成——
 *             本服务不订阅任何按键事件。
```

- [ ] **Step 5: `components/third_party/README.md` 当前状态**

把「当前状态」表格里 `pico_fido_adapter` 那一行删掉，并把「关于 `pico_fido_adapter`」整节删除。表格只剩：

```markdown
| 文件 | 是什么 |
| :--- | :--- |
| `lvgl_adapter.c` / `include/lvgl_adapter.h` | LVGL 接入点，**目前是桩**——LVGL 尚未 vendor 进来 |
| `CMakeLists.txt` | 把上面的适配器编进 `third_party` 组件 |
```

并在「预留的接入位」之前补一句：

```markdown
仓库里从来没有 `pico_fido` 源码。此前同名的占位适配器与其上层 `SecurityService`
已按 `docs/superpowers/specs/2026-10-03-amoled-security-prompt-design.md` 第 10 节删除；
真正的 FIDO2 认证器在 `components/ctap2/`。
```

- [ ] **Step 6: 两处文件头注释**

`main/main.cpp` 第 3 行：

```cpp
 * @brief 系统固件主入口 (Phase 6 更新：多 App 生命周期轮转与事件流集成)
```

改为：

```cpp
 * @brief 系统固件主入口
```

`components/services/services.cpp` 第 3 行：

```cpp
 * @brief 系统服务层统一实现 (Phase 5 更新：SecurityService 深入对接 pico_fido_adapter)
```

改为：

```cpp
 * @brief 系统服务层统一实现
```

- [ ] **Step 7: `components/ctap2/include/ctap2/ctap2.h` 的架构图**

第 8 行画着一条**从来不存在**的调用边：

```c
 *                                ├─→  ctap2_process()  ─→  SecurityService (用户到场)
```

真实的用户到场是 `components/ctap2/include/ctap2/ctap2_env.h` 里注入的 `ctap2_user_presence_fn` 回调，由 `main/ctap2_glue.c` 接 BOOT 键。改为：

```c
 *                                ├─→  ctap2_process()  ─→  用户到场回调（ctap2_env.h，由 main/ctap2_glue.c 注入）
```

**只改这一行注释，不改任何代码。** 这是本计划对“不修改 `components/ctap2/`”的唯一例外。

- [ ] **Step 8: 文档残留扫描**

```bash
grep -rn 'pico_fido_adapter\|SecurityService\|EVENT_SECURITY_CONFIRM\|security_confirm_req_t' --include="*.md" --include="*.c" --include="*.cpp" --include="*.h" . | grep -v '^./build/' | grep -v '^./docs/superpowers/'
```

预期：无输出（exit 1）。`docs/superpowers/` 下的 spec 与旧计划是历史记录，**允许保留**这些词。

- [ ] **Step 9: 构建与宿主测试**

```bash
. $IDF_PATH/export.sh
idf.py build
bash components/mkek/host_test/run.sh
bash components/ctap2/host_test/run.sh
```

预期：构建成功；`17/0`；`36/36`。

- [ ] **Step 10: 提交**

```bash
git add -A
git commit -m "docs: stop describing the removed fake FIDO2 confirmation path"
```

提交正文用中文逐条说明改了哪几处、每处原来错在哪。

---

## 待人工验证（无硬件时无法完成）

以下步骤本计划不执行，由用户在真机上完成，并在 PR 描述里如实标注为“未验证”：

1. **开机日志不再出现假路径**：刷入后确认日志里没有 `Phase 5 FIDO2 Integration Test` 与 `Phase 6 App Lifecycle Test`。
2. **真认证器不受影响**：webauthn.io 注册 + 登录照常通过（需已烧 eFuse，或按 `docs/mkek-provisioning.md` 前的未预置行为验证拒绝路径）。
3. **无错误复位**：连续数次断电重上电，确认没有 coredump、没有 `AppManager` 相关崩溃（对应 Review Focus 第 2 条）。
