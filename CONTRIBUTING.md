# ESP32-S3 桌面终端工程开发与贡献指南

欢迎参与本工程的开发。为了保证项目在接入更多驱动与服务时的可维护性，请严格遵守以下开发规范。

---

## 1. 五层依赖强约束

$$\text{App} \longrightarrow \text{Service} \longrightarrow \text{HAL} \longrightarrow \text{Driver} \longrightarrow \text{Board}$$

* ❌ **禁止跨层调用**：`App` 严禁包含 `hal` 或 `driver` 的头文件，禁止直接操作 GPIO/I2C/SPI。
* ❌ **禁止模块耦合直调**：模块间（如 Security 与 UI）必须通过 `event_bus` 发布/订阅消息，禁止直接 include 对方服务。
* ❌ **禁止修改第三方库源码**：外部库一旦接入（Git Submodule 放 `components/third_party/`，或经 ESP-IDF 组件管理器引入），其源码必须保持原样，只能在自己写的 adapter 里包一层。
  注意：`components/third_party/` 目录**当前只有本项目自己写的 adapter 与桩，尚无外部库真正接入**，本规范是为将来准备的。

---

## 2. 硬件驱动开发规范

1. **统一硬件引脚**：任何新引脚定义必须添加至 `components/board/include/board_config.h`。
2. **错误码校验**：所有 I2C / SPI / I2S 底层通信必须校验返回值（如 `ESP_OK`），严禁静默吞掉通信错误。
3. **禁止非必要的阻塞**：驱动代码中禁止使用死循环无限等待，需设置合理超时。

---

## 3. 函数中文注释规范

所有导出函数及头文件方法必须包含规范中文 Doxygen 注释：

```cpp
/**
 * @brief 函数简要说明
 * 
 * @details
 * 传入参数：
 *   - param1: [in] 入参说明
 *   - param2: [out] 出参说明
 * 做哪些处理：内部算法与硬件控制逻辑
 * 返回哪些值：
 *   - ESP_OK: 执行成功
 *   - ESP_FAIL: 失败及状态码含义说明
 */
```
