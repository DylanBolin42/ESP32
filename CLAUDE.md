# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

ESP-IDF firmware for the **Waveshare ESP32-S3-Touch-AMOLED-1.8** desktop terminal (ESP32-S3R8, 8 MB PSRAM, 16 MB flash, 368×448 AMOLED, AXP2101 PMIC, PCF85063 RTC, ES8311 codec).

All documentation, log strings, and code comments are in **Simplified Chinese**. Match that when adding or editing code — do not switch to English comments.

`README.md` is the authoritative hardware/architecture reference (full pinout table and the event-ID table). `CONTRIBUTING.md` defines the layering rules.

## Build / flash

Requires ESP-IDF v5.x on `IDF_PATH` (components use `idf_component_register` and the split `esp_driver_i2c` / `esp_driver_gpio` drivers). `idf.py` is not on `PATH` in a bare shell.

```bash
. $IDF_PATH/export.sh
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor   # Ctrl-] to exit monitor
idf.py menuconfig
```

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
      ui_service_update(); AppManager::getInstance().update();
```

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
| Vendored third-party lib | adapter in `components/third_party/`; never edit the vendored source itself |
| Managed component (Component Manager) | `idf_component.yml` next to the component, **and** an explicit `REQUIRES` entry in its `CMakeLists.txt` so "who pulled this in" is visible without reading the manifest |

### Known gaps (headers exist, no implementation yet)

`components/hal_layer/include/hal_layer/{wifi,imu,storage}_hal.h` declare functions but have **no `.c` files**, are absent from `components/hal_layer/CMakeLists.txt`, and are not called by `hal_init_all()`. Implementing them means creating the source, wiring it into both the CMake list and `hal_init_all()`. `components/hal_layer/hal.h` includes those headers, so they currently only compile as declarations.

`usb_hal` is the exception: it **is** implemented (`components/hal_layer/usb_hal.c`), but `usb_hal_init()` is called from the CTAP2 assembly point (`main/ctap2_usb_glue.c:84`), **not** from `hal_init_all()`. The upstream report callback has to be registered before init — the host may start sending reports the instant it enumerates.

## Event bus semantics

`components/event_bus/event_bus.cpp` — `event_bus_publish` dispatches **synchronously on the caller's task**, and it deliberately releases the mutex before invoking callbacks, so a callback may publish or subscribe (`event_bus_subscribe` de-duplicates identical event/callback/ctx triples).

Because dispatch is synchronous, the `data` pointer is only valid for the duration of the `publish` call — pass a pointer to a stack-local payload struct (as `services.cpp` does), never a pointer to a temporary that goes out of scope.

## UI / LVGL isolation

Business apps must **never** `#include "lvgl.h"` or call `lv_*`. Apps draw only through the `UIService` abstraction using the opaque `ui_canvas_handle_t` obtained from `ui_service_create_app_canvas()`:

- `ui_service_create_app_canvas(app_name)` / `ui_service_destroy_app_canvas(canvas)`
- `ui_service_show_toast(title, message, ms, pos)`
- `ui_service_show_security_modal(prompt, timeout_ms)` / `ui_service_dismiss_security_modal()`

`UIService` is the sole LVGL caller; it bridges to `components/third_party/lvgl_adapter.{h,c}`. **LVGL is not yet vendored into the repo** — `lvgl_adapter` and the `ui_service_*` functions are currently logging stubs, so UI wiring can be developed and tested via logs before the library lands.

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
