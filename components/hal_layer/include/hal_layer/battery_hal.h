/**
 * @file battery_hal.h
 * @brief PMIC (AXP2101) 电源与电池状态硬件抽象层接口
 */

#ifndef BATTERY_HAL_H
#define BATTERY_HAL_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 PMIC / 电池硬件抽象层
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：初始化 AXP2101 I2C 接口，读取电源轨、充电状态及库仑计。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t battery_hal_init(void);

/**
 * @brief 获取电池电量百分比
 * 
 * @details
 * 传入参数：
 *   - percentage: [out] 输出电池电量百分比 (0 - 100)
 * 做哪些处理：通过 AXP2101 库仑计或 ADC 采集计算电量。
 * 返回哪些值：
 *   - ESP_OK: 获取电量成功
 */
esp_err_t battery_hal_get_percentage(uint8_t *percentage);

/**
 * @brief 查询电池是否处于充电状态及 USB 插入状态
 * 
 * @details
 * 传入参数：
 *   - is_charging: [out] 输出是否正在充电
 *   - is_usb_plugged: [out] 输出 USB 是否已插入
 * 做哪些处理：读取 AXP2101 状态寄存器。
 * 返回哪些值：
 *   - ESP_OK: 查询成功
 */
esp_err_t battery_hal_get_status(bool *is_charging, bool *is_usb_plugged);

#ifdef __cplusplus
}
#endif

#endif // BATTERY_HAL_H
