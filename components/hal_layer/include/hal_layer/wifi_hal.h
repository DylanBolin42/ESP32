/**
 * @file wifi_hal.h
 * @brief WiFi / BLE 硬件抽象接口
 */

#ifndef WIFI_HAL_H
#define WIFI_HAL_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 WiFi 物理层抽象
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：初始化 ESP32-S3 WiFi MAC/PHY 硬件逻辑（桩）。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t wifi_hal_init(void);

#ifdef __cplusplus
}
#endif

#endif // WIFI_HAL_H
