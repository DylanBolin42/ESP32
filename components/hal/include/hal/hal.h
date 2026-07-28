/**
 * @file hal.h
 * @brief HAL (Hardware Abstraction Layer) 统一汇总头文件
 * @details 汇总暴露 display, audio, button, rtc, battery, imu, storage, wifi, usb 抽象接口
 */

#ifndef HAL_H
#define HAL_H

#include "esp_err.h"
#include "hal/display_hal.h"
#include "hal/audio_hal.h"
#include "hal/button_hal.h"
#include "hal/rtc_hal.h"
#include "hal/battery_hal.h"
#include "hal/imu_hal.h"
#include "hal/storage_hal.h"
#include "hal/wifi_hal.h"
#include "hal/usb_hal.h"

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
