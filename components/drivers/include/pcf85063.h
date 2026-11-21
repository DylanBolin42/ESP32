/**
 * @file pcf85063.h
 * @brief PCF85063 RTC 外部时钟芯片驱动头文件
 */

#ifndef PCF85063_H
#define PCF85063_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief RTC 日期时间结构体
 *
 * @details
 * 本类型定义在驱动层而非 HAL 层。分层约束为 HAL → Driver（HAL 在上、驱动在下），
 * 驱动不得反向包含 hal_layer 的头文件。HAL 侧通过 rtc_hal.h 间接获得本类型。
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
 * @brief 初始化 PCF85063 RTC 芯片驱动
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：检查 I2C 从机响应，清除 RTC 复位标志，配置 24 小时制。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 *   - ESP_ERR_NOT_FOUND: 未收到 I2C 应答
 */
esp_err_t pcf85063_init(void);

/**
 * @brief 从 PCF85063 寄存器读取当前时间并转为十进制
 * 
 * @details
 * 传入参数：
 *   - time: [out] 输出转码后的 RTC 日期时间结构体指针
 * 做哪些处理：读取 秒、分、时、日、月、年 寄存器，完成 BCD 码至 Binary 转换。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: time 参数为空
 */
esp_err_t pcf85063_read_time(rtc_time_t *time);

/**
 * @brief 读取当前时间，并报告它是否可信
 *
 * @details
 * 传入参数：
 *   - time: [out] 输出转码后的 RTC 日期时间结构体指针
 *   - oscillator_stopped: [out] true 表示晶振停过或字段越界，时间不可信
 * 做哪些处理：读时间寄存器、检查秒寄存器的 OS 位、校验字段范围。
 *             OS 位是"这块表掉过电"的唯一可靠证据——只看年份范围看不出来。
 * 返回哪些值：
 *   - ESP_OK: 读取成功（无论时间是否可信）
 *   - ESP_ERR_INVALID_ARG: time 参数为空
 *   - ESP_ERR_INVALID_STATE: 驱动尚未初始化
 */
esp_err_t pcf85063_read_time_checked(rtc_time_t *time, bool *oscillator_stopped);

/**
 * @brief 查询 RTC 驱动是否已初始化
 */
bool pcf85063_is_ready(void);

/**
 * @brief 将时间写入 PCF85063 寄存器
 * 
 * @details
 * 传入参数：
 *   - time: [in] 预备写入的目标日期时间结构体指针
 * 做哪些处理：将十进制转为 BCD 码并写入 PCF85063 相应寄存器。
 * 返回哪些值：
 *   - ESP_OK: 写入成功
 */
esp_err_t pcf85063_write_time(const rtc_time_t *time);

#ifdef __cplusplus
}
#endif

#endif // PCF85063_H
