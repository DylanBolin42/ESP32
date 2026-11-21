/**
 * @file BatteryService.h
 * @brief 电池与电源管理服务接口
 */

#ifndef BATTERY_SERVICE_H
#define BATTERY_SERVICE_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化电池与电源管理服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：当前只记录初始化完成；真正的 PMIC 初始化由 hal_init_all()
 *            通过 battery_hal_init() 完成。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t battery_service_init(void);

/**
 * @brief 读取电池电量与充电状态
 *
 * @details
 * 传入参数：
 *   - percent: [out] 电池电量百分比（0–100）；失败时置 0
 *   - is_charging: [out] 是否正在充电；失败时置 false
 * 做哪些处理：转发 battery_hal 的两次查询，并**把错误码原样上报**：
 *   先读电量，成功后再读充电状态。调用方据此区分"没接电池"与"总线故障"。
 * 返回哪些值：
 *   - ESP_OK: 两项都读取成功
 *   - ESP_ERR_INVALID_ARG: 输出指针为空
 *   - ESP_ERR_NOT_FOUND: PMIC 报告电池不在位（没接电池）
 *   - ESP_ERR_INVALID_STATE: PMIC / 电池 HAL 尚未就绪
 *   - 其它: I2C 读取失败时返回的底层错误码
 */
esp_err_t battery_service_get_info(uint8_t *percent, bool *is_charging);

#ifdef __cplusplus
}
#endif

#endif // BATTERY_SERVICE_H
