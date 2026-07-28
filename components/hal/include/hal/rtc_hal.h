/**
 * @file rtc_hal.h
 * @brief 外部 RTC (PCF85063) 硬件抽象层接口
 */

#ifndef RTC_HAL_H
#define RTC_HAL_H

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief RTC 日期时间结构体
 */
typedef struct {
    uint16_t year;   /**< 年份 (如 2026) */
    uint8_t month;   /**< 月份 (1 - 12) */
    uint8_t day;     /**< 日 (1 - 31) */
    uint8_t hour;    /**< 时 (0 - 23) */
    uint8_t minute;  /**< 分 (0 - 59) */
    uint8_t second;  /**< 秒 (0 - 59) */
} rtc_time_t;

/**
 * @brief 初始化 RTC 硬件抽象层
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：探测 I2C 总线上的 PCF85063 芯片，校验配置寄存器。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 *   - ESP_ERR_NOT_FOUND: 未找到 RTC 芯片
 */
esp_err_t rtc_hal_init(void);

/**
 * @brief 从硬件读取当前时间
 * 
 * @details
 * 传入参数：
 *   - time: [out] 写入结果的 RTC 时间结构体指针
 * 做哪些处理：通过 I2C 通讯读取 PCF85063 时间寄存器并转换为 BCD。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: time 参数为空
 */
esp_err_t rtc_hal_get_time(rtc_time_t *time);

/**
 * @brief 设置 RTC 硬件当前时间
 * 
 * @details
 * 传入参数：
 *   - time: [in] 预备写入的目标时间结构体指针
 * 做哪些处理：将时间参数转为 BCD 格式写入 PCF85063 相应寄存器。
 * 返回哪些值：
 *   - ESP_OK: 设置成功
 */
esp_err_t rtc_hal_set_time(const rtc_time_t *time);

#ifdef __cplusplus
}
#endif

#endif // RTC_HAL_H
