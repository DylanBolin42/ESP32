# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

ESP-IDF firmware for the **Waveshare ESP32-S3-Touch-AMOLED-1.8** desktop terminal (ESP32-S3R8, 8 MB PSRAM, 16 MB flash, 368×448 AMOLED with a **CO5300** controller, FT3168 touch behind a TCA9554 IO expander, AXP2101 PMIC, PCF85063 RTC, ES8311 codec).

What the device actually does today: it is a **FIDO2 / CTAP2.1 passkey authenticator** over USB HID (`components/ctap2/`, wired to the board by `main/ctap2_glue.c`), with a touchscreen UI that shows the relying party and asks for user presence (`components/services/ui_prompt.c`).

Credentials take **two coexisting paths, split by the `rk` option**:

- `rk=false` — *stateless*. The private key is encrypted into a 93-byte credential ID that the platform stores; the device keeps nothing. `components/ctap2/ctap2_credential.c`, and its crypto uses the raw MKEK.
- `rk=true` — *resident / discoverable*. A 16-byte ID (`0x02 ‖ slot ‖ 13 random bytes`) points at an encrypted record in the `fidocreds` NVS partition via `components/credstore/`. Records are sealed under a **separate** HKDF-derived key so neither path can invalidate the other.

The two formats are distinguished **by length** (93 vs 16) — never by a type prefix on the ID, which would break every credential already sitting on a platform. `authenticatorGetNextAssertion (0x08)` and `authenticatorReset (0x07)` are implemented; `clientPin (0x06)` and built-in UV are **not**, so `GetInfo` does not declare `uv`, `clientPin` or `FIDO_2_1`. The `ClockApp` / `AIClientApp` / `LinuxMonitorApp` names still present in `components/apps/` are placeholders from the original framework scaffolding — they are registered but draw nothing and are never switched to.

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
| Service | new header in `components/services/include/services/`, add it to `services.h`, implement in `services.cpp`, call its `*_init()` from `services_init_all()` |
| App | register the instance in `apps_register_all()` (`components/apps/apps.cpp`); header in `components/apps/include/` |
| New system event | `#define` it in `components/event_bus/include/event_bus.h` (IDs are grouped by hex block: `0x00xx` system, `0x01xx` security, `0x02xx` notification, `0x03xx` network) |
| GPIO / bus pin | `components/board/include/board_config.h` **only** — never hardcode pins elsewhere |
| Resident-credential store record field | `components/ctap2/priv_include/ctap2_resident.h` (format table), `ctap2_resident_codec.c` (offsets), and `components/ctap2/host_test/resident_test.c` + `resident_reference.py` (independent encoder that cross-checks the offsets). Changing the layout invalidates every stored record |
| Vendored third-party lib | adapter in `components/third_party/`; never edit the vendored source itself |
| Managed component (Component Manager) | `idf_component.yml` next to the component, **and** an explicit `REQUIRES` entry in its `CMakeLists.txt` so "who pulled this in" is visible without reading the manifest |

### Known gaps (headers exist, no implementation yet)

`components/hal_layer/include/hal_layer/{wifi,imu,storage}_hal.h` declare functions but have **no `.c` files**, are absent from `components/hal_layer/CMakeLists.txt`, and are not called by `hal_init_all()`. Implementing them means creating the source, wiring it into both the CMake list and `hal_init_all()`. `components/hal_layer/hal.h` includes those headers, so they currently only compile as declarations.

`usb_hal` is the exception: it **is** implemented (`components/hal_layer/usb_hal.c`), but `usb_hal_init()` is called from the CTAP2 assembly point (`main/ctap2_usb_glue.c:84`), **not** from `hal_init_all()`. The upstream report callback has to be registered before init — the host may start sending reports the instant it enumerates.

CTAP2 gaps that are deliberate, not oversights:

- `clientPin (0x06)` is unimplemented, so `GetInfo` reports `clientPin:false` and no `pinUvAuthProtocols`. Do **not** declare `uv:true` / `FIDO_2_1` ahead of implementing them — platforms trust the declaration and then fail on the commands it implies.
- The store is **always injected**; whether it can be used is answered live by the optional `is_usable` hook (backed by `credstore_is_ready()`). When it reports false, `GetInfo` reports `rk:false` and `rk=true` registration is refused, so a device with a broken partition degrades to a stateless second-factor authenticator instead of running on a half-broken store. Never make init auto-erase the partition instead.
- That split exists so `authenticatorReset` can still reach `erase_all` while the store is unusable — those records are unreadable but still present, and reset is the only way to clear them. Reset deliberately does **not** consult `is_usable`; gating it there produces a reset that answers OK while erasing nothing.
- `credstore_erase_all()` erases and rebuilds the **whole partition** (never key-by-key): a partially failed key-by-key erase leaves deletions in the NVS page cache that the next ordinary commit would flush, silently desynchronising device and platform.
- Resident credentials die with the `fidocreds` partition. Stateless ones do not. `authenticatorReset` clears only the former (plus PIN state once PR2 lands) and never touches eFuse/MKEK.

Other stubs that still return success while doing nothing visible:

- `ui_service_show_toast()` only logs; no toast is drawn. `EVENT_NOTIFICATION_POSTED` therefore has no on-screen effect (including the boot notification in `main/main.cpp`).
- `ui_service_create_app_canvas()` / `ui_service_destroy_app_canvas()` only log; no canvas object is created.
- `ClockApp` / `AIClientApp` / `LinuxMonitorApp` are placeholders that draw nothing, and nothing calls `switchToApp()`. The screen is driven entirely by `ui_prompt.c`.
- If you write documentation or a boot message, describe what the firmware **does**, not the scaffolding that exists. Saying the device has clock/AI/monitor features when it is a FIDO2 authenticator is a defect, not marketing.

Replacing a stub with a real implementation means updating this list in the same commit.

## Event bus semantics

`components/event_bus/event_bus.cpp` — `event_bus_publish` dispatches **synchronously on the caller's task**, and it deliberately releases the mutex before invoking callbacks, so a callback may publish or subscribe (`event_bus_subscribe` de-duplicates identical event/callback/ctx triples).

Because dispatch is synchronous, the `data` pointer is only valid for the duration of the `publish` call — pass a pointer to a stack-local payload struct (as `services.cpp` does), never a pointer to a temporary that goes out of scope.

## Power management (screen off / deep sleep)

`components/services/PowerService.c` owns the policy; `components/hal_layer/power_hal.c`
is the HAL seam; `components/board/board.c::board_sleep()` performs the actual
`esp_deep_sleep_start()`.

Behavior:

- Idle screen only: after `CONFIG_POWER_SCREEN_OFF_TIMEOUT_S` (default 30 s) with no
  touch / BOOT / CTAP2 prompt / VBUS change, the AMOLED gets brightness 0,
  `0x28` (display off), then `0x10` (sleep in), and LVGL/QSPI rendering stops.
  Security prompts and result screens never time out.
- USB plugged: screen off only. Unplugged: after another
  `CONFIG_POWER_DEEP_SLEEP_DELAY_S` (default 300 s) **and** a confirmed VBUS-absent
  reading, enter deep sleep.
- Wake sources are touch INT (GPIO21) and BOOT (GPIO0), configured as
  `esp_sleep_enable_ext1_wakeup(..., ESP_EXT1_WAKEUP_ANY_LOW)`. The AXP2101 IRQ is
  not wired, so plugging USB does **not** wake the device.
- The wake touch/BOOT press only lights the screen; it is not forwarded to LVGL.
  A host CTAP2 prompt request wakes the screen without swallowing input.
- `board_init()` logs the RTC-memory deep-sleep wake count and whether GPIO21 or
  GPIO0 caused the wake.

Hard constraints:

- `DCDC1` is `VCC3V3` and feeds the ESP32, TCA9554, touch and display module.
  `axp2101_set_power_rail()` refuses to disable it; cutting it is a full-board
  power loss with no reset button.
- If the AXP2101 chip ID (`0x03` == `0x4A`) or any status read fails, PMIC use is
  degraded: screen-off still works, automatic deep sleep is disabled. Never deep
  sleep on an unknown power state.
- Deep sleep must keep DCDC1 enabled, otherwise the touch controller (and thus the
  wake source) loses power. Panel sleep-in is the only thing turned off.
- `CONFIG_PM_ENABLE` / DFS is deliberately off. Display is the dominant load;
  CPU frequency scaling is a separate, higher-risk change.

## UI / LVGL isolation

Business apps must **never** `#include "lvgl.h"` or call `lv_*`. Apps draw only through the `UIService` abstraction using the opaque `ui_canvas_handle_t` obtained from `ui_service_create_app_canvas()`:

- `ui_service_create_app_canvas(app_name)` / `ui_service_destroy_app_canvas(canvas)`
- `ui_service_show_toast(title, message, ms, pos)`
- `ui_service_security_prompt_show(&p)` / `ui_service_security_prompt_dismiss()`
- `ui_service_show_security_result(result)` — `SUCCEED` / `REJECTED` / `FAILED` are three distinct states; never collapse "user declined" into `FAILED`
- `ui_service_security_prompt_resolve(d)` / `ui_service_security_prompt_take_decision()` — the shared decision slot

`UIService` is the sole LVGL caller; it bridges to `components/third_party/lvgl_adapter.{h,c}`. LVGL **9.6** is pulled in by the IDF Component Manager (`lvgl/lvgl: ^9.6.0` in `components/services/idf_component.yml`) and is **not** vendored into the repo. The screen is actually driven today: `components/services/ui_prompt.c` draws the idle screen, the security prompt, and the result screens.

Rendering is **partial render into two 40-line PSRAM buffers, then one full-screen transfer** per frame from a separate PSRAM composite buffer. Arbitrary small windows produce torn edges on this panel; a full-screen window is stable (~50 fps, ~14.7 ms per transfer at 80 MHz QSPI). Any `lv_*` call must stay on the main-task `ui_service_update()` path — the prompt API only sets flags so it can be called from the CTAP2 worker task.

`lv_font_conv` output must be generated with `--no-compress`: `LV_USE_FONT_COMPRESSED` is off by default, and compressed glyphs otherwise render as silently blank.

## App framework

`AppFramework::App` (`components/app_framework/include/App.h`) is a pure-virtual interface: `init / update / draw / onEvent / destroy / getName`. `AppManager` is a singleton that owns registered apps and calls `update()` then `draw()` on the active app each frame.

Note: `AppManager::switchToApp()` calls `destroy()` on the current app before `init()`-ing the target, so **apps must be safely re-initializable** (re-create their canvas in `init()`, release it in `destroy()`). `getState()`/`pauseCurrentApp` exist but are stubs.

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
