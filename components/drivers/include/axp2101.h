/**
 * @file axp2101.h
 * @brief AXP2101 PMIC 电源管理芯片驱动头文件
 * @details 负责板载电源轨控制（ALDO1, BLDO1, DC-DC）、电池电量与库仑计采集、充电状态读取。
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
 * 做哪些处理：探测 I2C 器件芯片 ID，配置常规电源轨电压（ALDO1 3.3V, BLDO1 3.3V 屏供电），开启电量库仑计。
 * 返回哪些值：
 *   - ESP_OK: 初始化及电源轨开启成功
 *   - ESP_ERR_NOT_FOUND: 未找到 AXP2101 芯片
 *   - ESP_FAIL: I2C 通信失败
 */
esp_err_t axp2101_init(void);

/**
 * @brief 控制指定电源轨输出状态及电压
 * 
 * @details
 * 传入参数：
 *   - channel: [in] 电源轨编号 (如 0: ALDO1, 1: BLDO1)
 *   - voltage_mv: [in] 目标输出电压 (毫伏 mV)
 *   - enable: [in] 是否使能该电源轨
 * 做哪些处理：通过 I2C 写入 AXP2101 对应电源通道控制与电压寄存器。
 * 返回哪些值：
 *   - ESP_OK: 设置成功
 *   - ESP_ERR_INVALID_ARG: 参数非法
 */
esp_err_t axp2101_set_power_rail(uint8_t channel, uint16_t voltage_mv, bool enable);

/**
 * @brief 获取电池当前剩余电量百分比
 * 
 * @details
 * 传入参数：
 *   - out_percent: [out] 接收电量百分比结果的指针 (0 - 100)
 * 做哪些处理：读取 AXP2101 内部电量库仑计 SOC 寄存器。
 * 返回哪些值：
 *   - ESP_OK: 获取成功
 *   - ESP_ERR_INVALID_ARG: out_percent 为空
 */
esp_err_t axp2101_get_battery_percent(uint8_t *out_percent);

/**
 * @brief 查询 USB 插入状态与电池充电状态
 * 
 * @details
 * 传入参数：
 *   - is_charging: [out] 是否处于充电状态
 *   - is_usb_plugged: [out] USB VBUS 是否接入
 * 做哪些处理：读取 AXP2101 电源状态寄存器 0x00 / 0x01。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 */
esp_err_t axp2101_get_power_status(bool *is_charging, bool *is_usb_plugged);

#ifdef __cplusplus
}
#endif

#endif // AXP2101_H
