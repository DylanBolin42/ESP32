/**
 * @file pcf85063.h
 * @brief PCF85063 RTC 外部时钟芯片驱动头文件
 */

#ifndef PCF85063_H
#define PCF85063_H

#include "hal/rtc_hal.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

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
