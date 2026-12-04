/**
 * @file axp2101.h
 * @brief AXP2101 PMIC 电源管理芯片驱动头文件
 * @details 只提供**读**路径：电量、充电状态、VBUS 与电池在位。
 *
 * @note 本板显示与触摸供电由 TCA9554 控制，驱动刻意不写电源轨寄存器；
 *       贸然配置会改变已经点亮的板子的供电状态。
 */

#ifndef AXP2101_H
#define AXP2101_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 AXP2101 PMIC 驱动
 *
 * @details
 * 传入参数：无
 * 做哪些处理：在板级共享 I2C 总线挂载 0x34，读取 STATUS1 完成探测。
 * 返回哪些值：
 *   - ESP_OK: 芯片应答
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未创建
 *   - ESP_ERR_NOT_FOUND: 0x34 无应答
 *   - 其它: I2C 通信返回的错误码
 */
esp_err_t axp2101_init(void);

/**
 * @brief 查询 PMIC 是否已完成探测
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回 axp2101_init() 是否成功。
 * 返回哪些值：
 *   - true: 芯片已就绪，状态寄存器可读
 *   - false: 未初始化或探测失败
 */
bool axp2101_is_ready(void);

/**
 * @brief 查询电池是否在位
 *
 * @details
 * 传入参数：
 *   - out_present: [out] true 表示 STATUS1 bit3 检测到电池
 * 做哪些处理：读状态寄存器 0x00。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: out_present 为空
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 */
esp_err_t axp2101_is_battery_present(bool *out_present);

/**
 * @brief 获取电池当前剩余电量百分比
 *
 * @details
 * 传入参数：
 *   - out_percent: [out] 接收电量百分比 (0 - 100)
 * 做哪些处理：先确认电池在位，再读库仑计寄存器 0xA4。
 * 返回哪些值：
 *   - ESP_OK: 获取成功
 *   - ESP_ERR_INVALID_ARG: out_percent 为空
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 *   - ESP_ERR_NOT_FOUND: 电池不在位
 */
esp_err_t axp2101_get_battery_percent(uint8_t *out_percent);

/**
 * @brief 查询 USB 插入状态与电池充电状态
 *
 * @details
 * 传入参数：
 *   - is_charging: [out] 是否处于充电状态
 *   - is_usb_plugged: [out] USB VBUS 是否有效
 * 做哪些处理：读状态寄存器 0x00 / 0x01。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: 任一输出指针为空
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 */
esp_err_t axp2101_get_power_status(bool *is_charging, bool *is_usb_plugged);

/**
 * @brief 控制指定电源轨输出状态及电压（保留接口，不写寄存器）
 *
 * @details
 * 传入参数：
 *   - channel: [in] 电源轨编号（忽略）
 *   - voltage_mv: [in] 目标电压（忽略）
 *   - enable: [in] 是否使能（忽略）
 * 做哪些处理：只打调试日志。本板电源轨由硬件/TCA9554 决定，
 *            关闭 DCDC1 等于整板断电且没有 RESET 键。
 * 返回哪些值：
 *   - ESP_OK: 永远成功（请求被忽略）
 */
esp_err_t axp2101_set_power_rail(uint8_t channel, uint16_t voltage_mv, bool enable);

#ifdef __cplusplus
}
#endif

#endif // AXP2101_H
