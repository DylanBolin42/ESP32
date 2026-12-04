/**
 * @file power_hal.h
 * @brief 系统电源与睡眠硬件抽象层接口
 * @details 向下对接 AXP2101 与板级深睡实现，向上只暴露服务层需要的
 *          电源状态与深睡入口。服务层不得直接包含 axp2101.h 或 board.h。
 */

#ifndef POWER_HAL_H
#define POWER_HAL_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化电源 HAL
 *
 * @details
 * 传入参数：无
 * 做哪些处理：检查 AXP2101 是否已在 board_init() 中探测成功，并打印
 *            电源状态。PMIC 不可用时只告警，不中止启动。
 * 返回哪些值：
 *   - ESP_OK: 初始化完成（无论 PMIC 是否可用）
 */
esp_err_t power_hal_init(void);

/**
 * @brief 查询 PMIC 是否可用
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回 AXP2101 是否已完成探测。
 * 返回哪些值：
 *   - true: 电源状态可读，允许自动深睡
 *   - false: 电源状态不可知，必须禁用自动深睡
 */
bool power_hal_pmic_ready(void);

/**
 * @brief 查询 USB VBUS 是否有效
 *
 * @details
 * 传入参数：
 *   - out_present: [out] true 表示已接 USB 电源
 * 做哪些处理：读取 AXP2101 状态寄存器 0x00 bit5。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: out_present 为空
 *   - ESP_ERR_INVALID_STATE: PMIC 不可用
 *   - 其它: I2C 错误
 */
esp_err_t power_hal_is_usb_present(bool *out_present);

/**
 * @brief 查询电池是否在位
 *
 * @details
 * 传入参数：
 *   - out_present: [out] true 表示检测到电池
 * 做哪些处理：读取 AXP2101 状态寄存器 0x00 bit3。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: out_present 为空
 *   - ESP_ERR_INVALID_STATE: PMIC 不可用
 *   - 其它: I2C 错误
 */
esp_err_t power_hal_is_battery_present(bool *out_present);

/**
 * @brief 获取电池电量百分比
 *
 * @details
 * 传入参数：
 *   - out_percent: [out] 电量百分比 (0 - 100)
 * 做哪些处理：读取 AXP2101 库仑计寄存器 0xA4。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: out_percent 为空
 *   - ESP_ERR_INVALID_STATE: PMIC 不可用或电池不在位
 *   - 其它: I2C 错误
 */
esp_err_t power_hal_get_battery_percent(uint8_t *out_percent);

/**
 * @brief 进入深睡，等待触摸或 BOOT 键唤醒
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 board_sleep(BOARD_SLEEP_DEEP)。深睡期间 DCDC1 保持输出，
 *            触摸控制器与 TCA9554 继续供电，GPIO21 / GPIO0 作为 ext1 唤醒源。
 * @note 正常情况下本函数不返回：esp_deep_sleep_start() 会重启芯片。
 * 返回哪些值：
 *   - ESP_OK: 仅在深睡入口失败并以某种方式返回时出现（异常路径）
 *   - 其它: board_sleep() 返回的错误码
 */
esp_err_t power_hal_enter_deep_sleep(void);

#ifdef __cplusplus
}
#endif

#endif // POWER_HAL_H
