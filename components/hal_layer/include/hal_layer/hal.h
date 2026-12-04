/**
 * @file hal.h
 * @brief HAL (Hardware Abstraction Layer) 统一汇总头文件
 * @details 汇总暴露 display, audio, button, rtc, battery, imu, storage, ble, wifi, usb 抽象接口
 */

#ifndef HAL_H
#define HAL_H

#include "esp_err.h"
#include "hal_layer/display_hal.h"
#include "hal_layer/audio_hal.h"
#include "hal_layer/button_hal.h"
#include "hal_layer/rtc_hal.h"
#include "hal_layer/battery_hal.h"
#include "hal_layer/power_hal.h"
#include "hal_layer/touch_hal.h"
#include "hal_layer/imu_hal.h"
#include "hal_layer/storage_hal.h"
#include "hal_layer/ble_hal.h"
#include "hal_layer/wifi_hal.h"
#include "hal_layer/usb_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化所有硬件抽象层 (HAL)
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：依次调用各个外设 HAL 层的接口绑定与状态初始化。
 * 返回哪些值：
 *   - ESP_OK: 全局 HAL 初始化成功
 *   - ESP_FAIL: 某个 HAL 初始化失败
 */
esp_err_t hal_init_all(void);

#ifdef __cplusplus
}
#endif

#endif // HAL_H
