# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

ESP-IDF firmware for the **Waveshare ESP32-S3-Touch-AMOLED-1.8** desktop terminal (ESP32-S3R8, 8 MB PSRAM, 16 MB flash, 368×448 AMOLED with a **CO5300** controller, FT3168 touch behind a TCA9554 IO expander, AXP2101 PMIC, PCF85063 RTC, ES8311 codec).

What the device actually does today: it is a **FIDO2 / CTAP2.1 passkey authenticator** over USB HID (`components/ctap2/`, wired to the board by `main/ctap2_glue.c`), with a touchscreen UI that shows the relying party and asks for user presence (`components/services/ui_prompt.c`), **plus a desktop-terminal app layer** driven by `AppManager`: a clock home screen (2 s hold opens a wheel time picker), an app menu, a pull-down control center (brightness / volume / battery / **BLE scan and connect**), countdown / stopwatch, alarms with weekday repeat and an SD-card ringtone, and an SD-card music player with a drag-scroll track list (MP3 playback, M4A metadata only). An alarm covers whatever is on screen with a full-screen `ring` app. The clock home screen (`"home"`) is the default foreground app.

The authenticator path is unchanged by that app layer: while a security prompt is on screen, `ui_input` and `ButtonService` stop publishing events so touch and BOOT belong to CTAP2.

All documentation, log strings, and code comments are in **Simplified Chinese**. Match that when adding or editing code — do not switch to English comments.

`README.md` is the authoritative hardware/architecture reference (full pinout table and the event-ID table). `CONTRIBUTING.md` defines the layering rules.

## Build / flash

Requires ESP-IDF v5.x on `IDF_PATH` (components use `idf_component_register` and the split `esp_driver_i2c` / `esp_driver_gpio` drivers). `idf.py` is not on `PATH` in a bare shell.

```bash
export PATH=/usr/bin:$PATH      # 必须先做：否则 ~/.local 下的 py3.12 venv 会盖掉 IDF 自己的 py3.14 venv
. $IDF_PATH/export.sh
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor   # Ctrl-] to exit monitor
idf.py menuconfig
```

For the USB HID variant, build with `-D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hid"`. In that mode there is **no serial console**: logs are retrieved over CTAPHID with the vendor log command `0x40` (`components/ctap2/host_test/ctaphid_client.py --log`), from the `ctaplog` flash partition, or from a coredump.

Flashing from `build/`: `python -m esptool --chip esp32s3 -p /dev/ttyACM0 --before no_reset --after watchdog_reset write_flash "@flash_args"`. That requires manually entering download mode first (the board has no RESET button): long-press PWR ~6 s, hold BOOT, tap PWR, release BOOT — then `lsusb | grep 303a` must show `303a:1001` (download mode) rather than `303a:4a01` (application running).

There is **no linter**. Two host test suites exist: `components/mkek/host_test/run.sh` and `components/ctap2/host_test/run.sh`. Firmware verification is otherwise done by flashing and reading logs. Build-time defaults live in `sdkconfig.defaults` (the USB HID variant overlays `sdkconfig.hid`).

## Overridden ESP-IDF component: `components/fatfs`

`components/fatfs/` is a copy of ESP-IDF v5.5's `components/fatfs`; a project component with the same name takes precedence over the IDF one, so `$IDF_PATH` stays untouched. The only functional change is `FF_FS_EXFAT 0 → 1` in `src/ffconf.h` — ESP-IDF hardcodes it off and has no Kconfig switch, which makes every factory-formatted card larger than 32 GB (exFAT) fail with `FR_NO_FILESYSTEM (13)`.

Two `sdkconfig.defaults` entries are required by that override: `CONFIG_FATFS_USE_LABEL=y` (the exFAT directory walk references `FF_USE_LABEL` in a normal C expression, so an unset symbol breaks the build) and `CONFIG_FATFS_API_ENCODING_UTF_8=y` (the OEM code page turns CJK directory names into `?`, and `opendir` then fails with `EINVAL`). Upgrade steps and the exFAT patent caveat are in `components/fatfs/README.md`; when bumping ESP-IDF, re-copy the component and re-apply the one-line change.

## Layering (hard constraint — enforced by convention, not tooling)

```
App Layer → Service Layer → HAL Layer → Driver Layer → Board (BSP)
```

- **No cross-layer calls**: an App may not include `hal/` or `drivers/` headers or touch GPIO/I2C/SPI directly.
- **No direct module-to-module calls**: services communicate only through `event_bus` (pub/sub), never by including each other's headers. `NotificationService` publishing `EVENT_NOTIFICATION_POSTED` and `UIService` subscribing to it is the canonical example (see the sequence diagram in `README.md`).
- Dependencies are declared per component in each `components/*/CMakeLists.txt` via `REQUIRES`; that graph is the enforced subset of the rule above. Adding an include usually means adding a `REQUIRES` entry.

## Boot flow

`main/main.cpp::app_main` runs a fixed sequence — follow it when adding anything:

```
board_init() → event_bus_init() → hal_init_all() → services_init_all()
  → apps_register_all() → publish EVENT_SYS_BOOT_COMPLETE → ~100 Hz loop:
      power_service_update(); ui_service_update(); AppManager::update();
```

`power_service_update()` 必须排在 `ui_service_update()` 之前：它可能在主任务里
关闭/点亮面板或进入深睡。屏幕熄灭时 `ui_service_update()` 与 App 更新都跳过。

`hal_init_all()` (`components/hal_layer/hal.c`) and `services_init_all()` (`components/services/services.cpp`) are explicit ordered lists of `*_init()` calls.

## Registration points for common changes

Most "add a thing" tasks touch a specific list in addition to the new file:

| Adding… | Must also edit |
| :--- | :--- |
| HAL peripheral | `components/hal_layer/CMakeLists.txt` (`SRCS`) **and** `hal_init_all()` in `components/hal_layer/hal.c` |
| Service | new header in `components/services/include/services/`, add it to `services.h`, implement in `components/services/<name>.c`, add the source to `components/services/CMakeLists.txt` (`SRCS`), call its `*_init()` from `services_init_all()` |
| App | register the instance in the array inside `apps_register_all()` (`components/apps/apps.cpp`); header in `components/apps/include/`; source in `components/apps/CMakeLists.txt` (`SRCS`) |
| New system event | `#define` it in `components/event_bus/include/event_bus.h` (IDs are grouped by hex block; UI touch/gesture are `0x0040`–`0x004F`, timers own `0x0070`–`0x007F`) |
| GPIO / bus pin | `components/board/include/board_config.h` **only** — never hardcode pins elsewhere |
| Vendored third-party lib | adapter in `components/third_party/`; never edit the vendored source itself |
| Managed component (Component Manager) | `idf_component.yml` next to the component, **and** an explicit `REQUIRES` entry in its `CMakeLists.txt` so "who pulled this in" is visible without reading the manifest |

### Known gaps

`components/hal_layer/include/hal_layer/{wifi}_hal.h` declares functions but has **no `.c` file**, is absent from `components/hal_layer/CMakeLists.txt`, and is not called by `hal_init_all()`. `imu_hal`, `storage_hal` and `ble_hal` are implemented and wired; `ble_hal` wraps **NimBLE in central-only mode** (scan / connect / disconnect), enabled by `CONFIG_BT_ENABLED` + `CONFIG_BT_NIMBLE_ENABLED` in `sdkconfig.defaults`. Bluetooth is not a driving feature: `hal_init_all()` only warns when BLE init fails and the control center shows `Off`.

`usb_hal` is the exception: it **is** implemented (`components/hal_layer/usb_hal.c`), but `usb_hal_init()` is called from the CTAP2 assembly point (`main/ctap2_usb_glue.c:84`), **not** from `hal_init_all()`. The upstream report callback has to be registered before init — the host may start sending reports the instant it enumerates.

Remaining stubs that still return success while doing nothing visible:

- `ui_service_show_toast()` only logs; no toast is drawn. `EVENT_NOTIFICATION_POSTED` therefore has no on-screen effect (including the boot notification in `main/main.cpp`).
- The `*Service.h` headers left over from the original scaffold (`AIService`, `NetworkService`, `OTAService`, `USBService`, `LinuxMonitorService`, `DisplayService`, `AudioService`) have no implementations. `DeviceService` / `ImuService` / `TimerService` / `MusicService` / `BleService` are the real ones.
- `AppManager::getState()`-style pause/resume exists but nothing pauses an app in practice.
- If you write documentation or a boot message, describe what the firmware **does**, not the scaffolding that exists.

Replacing a stub with a real implementation means updating this list in the same commit.

## Event bus semantics

`components/event_bus/event_bus.cpp` — `event_bus_publish` dispatches **synchronously on the caller's task**, and it deliberately releases the mutex before invoking callbacks, so a callback may publish or subscribe (`event_bus_subscribe` de-duplicates identical event/callback/ctx triples).

Because dispatch is synchronous, the `data` pointer is only valid for the duration of the `publish` call — pass a pointer to a stack-local payload struct (as `services.cpp` does), never a pointer to a temporary that goes out of scope.

## Power management (screen off / deep sleep)

`components/services/PowerService.c` owns the policy; `components/hal_layer/power_hal.c`
is the HAL seam; `components/board/board.c::board_sleep()` performs the actual
`esp_deep_sleep_start()`.

Behavior:

- Idle screen off: after `CONFIG_POWER_SCREEN_OFF_TIMEOUT_S` (default 30 s) with no
  touch / BOOT event on any screen, the AMOLED gets brightness 0, display off,
  then sleep in, and LVGL/QSPI rendering stops. Security prompts, result screens
  and a ringing alarm never time out.
- USB plugged: screen off only. Unplugged: after another
  `CONFIG_POWER_DEEP_SLEEP_DELAY_S` (default 300 s) **and** a confirmed VBUS-absent
  reading, enter deep sleep. Deep sleep is also held off while any alarm is
  enabled, a countdown/stopwatch is running or paused, or music is playing —
  those publish `EVENT_POWER_HOLD`, because sleep would silently stop them.
- Wake sources are touch INT (GPIO21) and BOOT (GPIO0), configured as
  `esp_sleep_enable_ext1_wakeup(..., ESP_EXT1_WAKEUP_ANY_LOW)`. The AXP2101 IRQ is
  not wired, so plugging USB does **not** wake the device.
- Input services keep polling while the screen is off. A touch or BOOT press
  publishes `EVENT_POWER_WAKE_REQUEST` and that entire press is swallowed
  (until release); it never reaches LVGL, gesture recognition or an App.
  A host CTAP2 prompt request wakes the screen without swallowing input.
- `board_init()` logs the RTC-memory deep-sleep wake count and whether GPIO21 or
  GPIO0 caused the wake. `PowerService` repeats that count every 30 s alongside
  NVS-recorded attempt counters (`powerdiag` namespace: unplug, screen-off after
  unplug, sleep attempt, stage code), so deep sleep can be proven from a running
  device even though the first boot log after waking has no serial attached.

Hard constraints:

- `DCDC1` is `VCC3V3` and feeds the ESP32, TCA9554, touch and display module.
  The AXP2101 driver deliberately never writes rail registers; cutting DCDC1
  is a full-board power loss with no reset button.
- If the AXP2101 probe or any status read fails, PMIC use is degraded:
  screen-off still works, automatic deep sleep is disabled. Never deep sleep on
  an unknown power state.
- Deep sleep must keep DCDC1 enabled, otherwise the touch controller (and thus the
  wake source) loses power. Panel sleep-in is the only thing turned off.
- `CONFIG_PM_ENABLE` / DFS is deliberately off. Display is the dominant load;
  CPU frequency scaling is a separate, higher-risk change.

## UI / LVGL isolation

Business apps must **never** `#include "lvgl.h"`, call `lv_*`, or include `hal_layer/` / `drivers/` headers. Screen content goes through `components/services/include/services/ui_draw.h`, which exposes exactly six primitives on an app canvas (`ui_canvas_handle_t` from `ui_service_create_app_canvas()`):

- `ui_draw_rect(&r)` — filled / rounded rect, circle when `radius ≥ h/2` and `w == h`
- `ui_draw_text(&t, text)` — four font sizes (14/24/28/48), left/center/right anchoring
- `ui_draw_create_layer(w, h, &pixels)` — full-screen RGB565 PSRAM layer for per-pixel animation, flushed with `ui_draw_layer_flush()`
- `ui_draw_reset()` — drop the canvas contents (rebuild-on-change)
- `ui_draw_move(item, x, y)` — reposition an existing object, re-applying its creation-time anchor
- `ui_draw_set_visible(item, visible)` — show/hide without destroying

These are **retained mode**: every call creates a real object, so create static UI once in `init()`, update changing values with `ui_draw_text_update()` / `ui_draw_rect_update()` / `ui_draw_move()`, and only `ui_draw_reset()` when the screen layout truly changes. Never create objects unconditionally in `update()`/`draw()` — those run on every main-loop iteration.

Reusable app-level widgets live in `components/apps/include/UiWidgets.h`: `UiWheel` (vertical scroll wheel used by clock / countdown / alarm time pickers) and `UiScrollList` (drag-scroll list with snap and scrollbar). They are built from the primitives above — no LVGL widgets — by keeping a fixed set of visible row objects and moving them each frame. Call `update()` on them every frame or the snap animation never advances. While a wheel is being dragged, `on_touch_move()` owns its position; `update()` must only run the snap/inertia animation after release, otherwise the animation pulls the wheel back toward the touch-down position every frame (that was the "one step per gesture / jitter at the edge" bug). Row text is produced by a callback, so lists of thousands of entries cost no extra memory. The list does not clip: its height must be an exact multiple of `row_h`.

Device data reaches an app only through services (never HAL): `DeviceService` (brightness/volume), `ImuService`, `RTCService`, `BatteryService`, `TimerService`, `MusicService`, `BleService`, `SettingsService`.

Still `UIService` that owns the rest of the LVGL surface:

- `ui_service_create_app_canvas(app_name)` / `ui_service_destroy_app_canvas(canvas)`
- `ui_service_show_toast(title, message, ms, pos)`
- `ui_service_security_prompt_show(&p)` / `ui_service_security_prompt_dismiss()`
- `ui_service_show_security_result(result)` — `SUCCEED` / `REJECTED` / `FAILED` are three distinct states; never collapse "user declined" into `FAILED`
- `ui_service_security_prompt_resolve(d)` / `ui_service_security_prompt_take_decision()` — the shared decision slot

`UIService` is the sole LVGL caller; it bridges to `components/third_party/lvgl_adapter.{h,c}`. LVGL **9.6** is pulled in by the IDF Component Manager (`lvgl/lvgl: ^9.6.0` in `components/services/idf_component.yml`) and is **not** vendored into the repo. The screen is driven by `components/services/ui_prompt.c` (idle screen, security prompt, result screens) plus the active app's canvas.

Rendering is **partial render into two 40-line PSRAM buffers, then one full-screen transfer** per frame from a separate PSRAM composite buffer. Arbitrary small windows produce torn edges on this panel; a full-screen window is stable (~50 fps). The full-screen window is sent as several SPI transactions of at most **16 KB** (`LCD_MAX_TRANSFER_BYTES` in `components/drivers/amoled_panel.c`): ESP32-S3 GPSPI DMA cannot read PSRAM, so `spi_master` first allocates a temporary internal-RAM DMA buffer of the same size, and with BLE enabled the largest free internal DMA block is only ~31 KB — a single 322 KB transfer returns `ESP_ERR_NO_MEM` every frame and the panel never lights. Any `lv_*` call must stay on the main-task `ui_service_update()` path — the prompt API only sets flags so it can be called from the CTAP2 worker task.

`lv_font_conv` output must be generated with `--no-compress`: `LV_USE_FONT_COMPRESSED` is off by default, and compressed glyphs otherwise render as silently blank.

## App framework

`AppFramework::App` (`components/app_framework/include/App.h`) is a pure-virtual interface: `init / update / draw / onEvent / destroy / getName`. `AppManager` is a singleton that owns registered apps and calls `update()` then `draw()` on the active app each frame.

`onEvent()` returns `bool` — `true` means "I handled it". `AppManager` forwards touch (`EVENT_UI_TOUCH_*`), BOOT (`EVENT_KEY_BOOT_*`) and swipe events to the foreground app, then falls back to a **name-based default routing** when the app declines:

| Event | Default action |
| :--- | :--- |
| `EVENT_KEY_BOOT_UP` (short press) | in `home` → switch to `menu`; anywhere else → switch to `home` |
| `EVENT_KEY_BOOT_LONG` (≥ 800 ms) | not in `home` → switch to `home`, and swallow the following `BOOT_UP`; ignored while `ring` is active (the ring screen is modal) |
| `EVENT_UI_SWIPE_DOWN` | not in `control` → switch to `control` |
| `EVENT_UI_SWIPE_RIGHT` | not in `home` → switch to `home`; apps with horizontal drags (control-center sliders) consume it themselves |
| `EVENT_UI_TOUCH_LONG_PRESS` | no default action, forwarded to the app |

BOOT's app-level meaning is bound to **release**, not press: long-press is the global "back to home" escape hatch. That exists because apps like `countdown` consume every BOOT press for start/pause, and without it there is no way out of such a screen — found during on-device verification, not by reading the code.

`EVENT_UI_TOUCH_LONG_PRESS` fires once after a 2 s hold and the following `TOUCH_UP` is **suppressed**, so an app never has to tell "long press" from "long press then release". Every tap-to-edit entry point (clock face, countdown time, alarm row) is bound to it; a single tap only selects or toggles.

`ring` is not a menu entry (`menu_app.cpp` skips it): `AppManager` switches to it on `EVENT_TIMER_ALARM_FIRED` and back to whatever was on screen when it is dismissed.

The names live in `namespace AppNames` (`home` / `menu` / `control`); the manager never includes a concrete app's header. An app must call `AppManager::requestSwitchTo()` from its own event callback — calling `switchToApp()` there would destroy the app while its own call stack is still on it.

Note: `AppManager::switchToApp()` calls `destroy()` on the current app before `init()`-ing the target, so **apps must be safely re-initializable** (re-create their canvas in `init()`, release it in `destroy()`), and anything that must survive a screen change (countdown, stopwatch, alarms) belongs in a service, not in the app.

## Code conventions

Exported C functions and C++ methods carry a Chinese Doxygen block in this exact shape:

```cpp
/**
 * @brief 函数简要说明
 *
 * @details
 * 传入参数：
 *   - param: [in] 入参说明
 * 做哪些处理：内部逻辑步骤
 * 返回哪些值：
 *   - ESP_OK: 成功
 *   - ESP_FAIL: 失败原因
 */
```

- C-compatible headers wrap declarations in `extern "C"` guards.
- Always check `esp_err_t` returns from I2C/SPI/I2S/HAL calls and propagate them — never silently swallow a bus error.
- No unbounded blocking loops in drivers; use timeouts.
