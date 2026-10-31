# Third Party Components

本目录用于**隔离外部库**：外部库放自己的子目录，**永不修改其源码**，只在本目录自己写的
adapter 里包一层。原因与做法见 `CONTRIBUTING.md` 第 1 节。

## 当前状态：本目录里没有外部库源码

外部依赖一律走 ESP-IDF 组件管理器（见下方「预留的接入位」），本目录只放**本项目自己写的
adapter**，不存放 `pico_fido/`、`lvgl/`、`tinyusb/`、`littlefs/` 这类子目录：

| 文件 | 是什么 |
| :--- | :--- |
| `lvgl_adapter.c` / `include/lvgl_adapter.h` | LVGL 与 `display_hal` / `touch_hal` 的桥接：分配 PSRAM 双缓冲、注册刷屏与触摸读回调、每轮整屏传输。**LVGL 本体由组件管理器拉取，不在本目录** |
| `CMakeLists.txt` | 把上面的适配器编进 `third_party` 组件 |

仓库里从来没有 `pico_fido` 源码。此前同名的占位适配器与其上层 `SecurityService`
已按 `docs/superpowers/specs/2026-10-03-amoled-security-prompt-design.md` 第 10 节删除；
真正的 FIDO2 认证器在 `components/ctap2/`。

## 预留的接入位

| 库 | 接入方式 | 谁包装它 |
| :--- | :--- | :--- |
| `tinyusb` | **已接入**——经组件管理器取 `espressif/esp_tinyusb`（IDF v5.x 起把 TinyUSB 移出了自带组件）。声明见 `components/hal_layer/idf_component.yml` | `usb_hal` |
| `lvgl` | **已接入**——`lvgl/lvgl: ^9.6.0`，声明见 `components/services/idf_component.yml`；业务 App 禁止 `include "lvgl.h"` | `UIService` + 本目录的 `lvgl_adapter` |
| `littlefs` | 待定 | `StorageService` |
| `esp-idf-lib` | 待定 | 各驱动 |
