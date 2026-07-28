# Third Party Components Placeholder

本目录用于占位与预留未来引入的第三方组件库。在 Phase 1 阶段严禁接入具体代码。

未来接入方式预留说明：

1. `pico_fido` (Git Submodule)
   - 目录：`components/third_party/pico_fido`
   - 说明：将以 Git Submodule 形式接入，禁止直接修改其源码，仅通过 `SecurityService` 包装 Adapter。

2. `lvgl`
   - 目录：`components/third_party/lvgl`
   - 说明：通过 ESP-IDF Component Manager 或 Git Submodule 接入，仅被 `UIService` 包含，禁止业务 App 直接 `include "lvgl.h"`。

3. `tinyusb`
   - 目录：`components/third_party/tinyusb`
   - 说明：提供 USB 描述符与协议栈抽象，被 `USBService` 封装。

4. `littlefs`
   - 目录：`components/third_party/littlefs`
   - 说明：提供文件系统存储驱动，被 `StorageService` 封装。

5. `esp-idf-lib`
   - 目录：`components/third_party/esp-idf-lib`
   - 说明：外设驱动扩展组件包。
