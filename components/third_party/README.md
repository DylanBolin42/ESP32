# Third Party Components

本目录用于**隔离外部库**：外部库放自己的子目录，**永不修改其源码**，只在本目录自己写的
adapter 里包一层。原因与做法见 `CONTRIBUTING.md` 第 1 节。

## 当前状态：没有任何外部库

目录里此刻只有本项目自己写的 adapter 与桩，**没有** `pico_fido/`、`lvgl/`、`tinyusb/`、
`littlefs/` 这类子目录：

| 文件 | 是什么 |
| :--- | :--- |
| `lvgl_adapter.c` / `include/lvgl_adapter.h` | LVGL 接入点，**目前是桩**——LVGL 尚未 vendor 进来 |
| `pico_fido_adapter.cpp` / `include/pico_fido_adapter.h` | 占位实现，见下节 |
| `CMakeLists.txt` | 把上面两个编进 `third_party` 组件 |

## 关于 `pico_fido_adapter`

**它并不是对某个 vendored `pico_fido` 库的适配层。** 仓库里从来没有 `pico_fido` 源码，
这个文件自身就是全部实现，而且是一套占位逻辑。真正的 FIDO2 认证器实现在
`components/ctap2/`，走的路径与它无关。

它**计划被删除**，理由与处置见
`docs/superpowers/specs/2026-10-03-amoled-security-prompt-design.md` 第 10 节。

## 预留的接入位

| 库 | 接入方式 | 谁包装它 |
| :--- | :--- | :--- |
| `tinyusb` | **已接入**——但不是走本目录，而是经 ESP-IDF 组件管理器取 `espressif/esp_tinyusb`（IDF v5.x 起把 TinyUSB 移出了自带组件）。声明见 `components/hal_layer/idf_component.yml` | `usb_hal` |
| `lvgl` | 待定（Submodule 或组件管理器） | `UIService`；业务 App 禁止 `include "lvgl.h"` |
| `littlefs` | 待定 | `StorageService` |
| `esp-idf-lib` | 待定 | 各驱动 |
