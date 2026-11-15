/**
 * @file RTCService.h
 * @brief 时钟与时间管理服务接口
 */

#ifndef RTC_SERVICE_H
#define RTC_SERVICE_H

#include <stdbool.h>
#include "esp_err.h"
#include "hal_layer/rtc_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t rtc_service_init(void);
esp_err_t rtc_service_get_datetime(rtc_time_t *datetime);

/**
 * @brief 读取当前时间并报告它是否可信
 *
 * @details
 * 传入参数：
 *   - datetime: [out] 当前 RTC 时间
 *   - oscillator_stopped: [out] true 表示晶振停过或字段越界，时间不可信
 * 做哪些处理：转调 rtc_hal_get_time_checked()。界面据此决定显示真实时间
 *            还是「未校准」提示，绝不把不可信读数当成正常时间展示。
 * 返回哪些值：
 *   - ESP_OK: 读取成功（无论时间是否可信）
 *   - ESP_ERR_INVALID_ARG: 输出指针为空
 *   - ESP_ERR_INVALID_STATE: RTC 驱动尚未初始化
 *   - 其它 esp_err_t: 底层 I2C 传输错误
 */
esp_err_t rtc_service_get_datetime_checked(rtc_time_t *datetime, bool *oscillator_stopped);

/**
 * @brief 设置 RTC 时间
 *
 * @details
 * 传入参数：
 *   - datetime: [in] 预备写入的时间
 * 做哪些处理：转调 rtc_hal_set_time()，由驱动转成 BCD 写入 PCF85063。
 *            驱动会在写成功后再读一次 OS 位，确认时间确实可信。
 * 返回哪些值：
 *   - ESP_OK: 写入成功
 *   - ESP_ERR_INVALID_ARG: 指针为空或字段越界（驱动拒绝写入）
 *   - ESP_ERR_INVALID_STATE: RTC 驱动尚未初始化
 *   - 其它 esp_err_t: 底层 I2C 传输错误
 */
esp_err_t rtc_service_set_datetime(const rtc_time_t *datetime);

#ifdef __cplusplus
}
#endif

#endif // RTC_SERVICE_H
