/**
 * @file DeviceService.h
 * @brief 设备整机可调项（屏幕亮度 / 播放音量）服务接口
 *
 * @details
 * App 层严禁包含 hal_layer/ 或 drivers/ 头文件，因此亮度与音量必须经本服务
 * 暴露。本服务只负责**把值下发给硬件**并缓存最近一次成功下发的值：
 * device_service_set_brightness() / device_service_set_volume() 立即调用
 * display_hal / audio_hal，**不写 NVS**——拖动手势会以 ~100 Hz 调用 setter，
 * 每次都落盘会把 NVS 写穿。
 *
 * 持久化不在这里，也不在服务内部调用 SettingsService：CLAUDE.md 规定服务之间
 * 只通过 event_bus 通信、不得直接互相调用。落盘由 App 层负责——ControlApp
 * 在 init() 里用 SettingsService 读回设置（键名 `brightness` / `volume`，
 * 命名空间 `settings`），在 EVENT_UI_TOUCH_UP 时写回一次。
 *
 * getter 返回的是本服务缓存的、上一次成功下发给硬件的值，不重新读硬件。
 * 值域统一为 0–100，越界会被钳制。
 */

#ifndef DEVICE_SERVICE_H
#define DEVICE_SERVICE_H

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** NVS 键名（命名空间由 SettingsService 固定为 "settings"）。 */
#define DEVICE_SERVICE_KEY_BRIGHTNESS      "brightness"
#define DEVICE_SERVICE_KEY_VOLUME          "volume"

/** 从未保存过设置时使用的默认亮度（百分比） */
#define DEVICE_SERVICE_DEFAULT_BRIGHTNESS  80
/** 从未保存过设置时使用的默认音量（百分比） */
#define DEVICE_SERVICE_DEFAULT_VOLUME      60

/**
 * @brief 初始化设备可调项服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 缓存值置为默认值（亮度 80、音量 60）；
 *   2. 把默认值下发到显示与音频 HAL；
 *   3. 任一步失败只记录警告，设备以降级状态继续启动。
 *   用户保存过的设置由 App 在 init() 里读回并随后覆盖（见文件头）。
 * 返回哪些值：
 *   - ESP_OK: 下发均成功
 *   - 其它: 首次下发 HAL 失败的错误码；后续步骤仍会继续
 * @note 必须在 hal_init_all() 之后调用。
 */
esp_err_t device_service_init(void);

/**
 * @brief 读取当前亮度
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回上次成功下发给 display_hal 的值，不访问硬件。
 * 返回哪些值：0–100 的亮度百分比
 */
uint8_t device_service_get_brightness(void);

/**
 * @brief 应用亮度（不持久化）
 *
 * @details
 * 传入参数：
 *   - percent: [in] 亮度百分比，大于 100 按 100 处理
 * 做哪些处理：钳制后调用 display_hal_set_brightness() 立即下发；
 *             **不写 NVS**，拖动手势期间可以高频调用。
 * 返回哪些值：
 *   - ESP_OK: 下发成功，缓存同步更新
 *   - 其它: display_hal_set_brightness() 的错误码；缓存保持不变
 */
esp_err_t device_service_set_brightness(uint8_t percent);

/**
 * @brief 读取当前音量
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回上次成功下发给 audio_hal 的值，不访问硬件。
 * 返回哪些值：0–100 的音量百分比
 */
uint8_t device_service_get_volume(void);

/**
 * @brief 应用音量（不持久化）
 *
 * @details
 * 传入参数：
 *   - percent: [in] 音量百分比，大于 100 按 100 处理
 * 做哪些处理：钳制后调用 audio_hal_set_volume() 立即下发。codec 未打开时
 *             audio_hal 会先保存，等下次 open 后应用。
 *             **不写 NVS**，拖动手势期间可以高频调用。
 * 返回哪些值：
 *   - ESP_OK: 下发（或保存待应用）成功，缓存同步更新
 *   - 其它: audio_hal_set_volume() 的错误码；缓存保持不变
 */
esp_err_t device_service_set_volume(uint8_t percent);

#ifdef __cplusplus
}
#endif

#endif // DEVICE_SERVICE_H
