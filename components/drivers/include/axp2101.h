/**
 * @file axp2101.h
 * @brief AXP2101 PMIC 电源管理芯片驱动头文件
 * @details 负责板载电源状态读取、电池电量 / 电压采集、充电参数读写，
 *          以及本板唯一已确认电源轨 DCDC1（VCC3V3）的状态查询。
 *
 * @note 寄存器地址与位定义取自 XPowersLib 的 AXP2101 实现与 AXP2101 数据手册。
 *       芯片 ID 寄存器 0x03 应读出 0x4A；读不到就视为 PMIC 不可用，
 *       调用方必须降级运行（熄屏可以继续，自动深睡必须禁用）。
 */

#ifndef AXP2101_H
#define AXP2101_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 本板唯一已在原理图确认的电源轨：DCDC1 → VCC3V3 */
#define AXP2101_RAIL_DCDC1          0

/**
 * @brief 初始化 AXP2101 PMIC 驱动
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 在板级共享 I2C 总线上挂载 0x34 从机；
 *   2. 读取芯片 ID 寄存器 0x03，确认值为 0x4A；
 *   3. 打印 VBUS / 电池 / 电量 / 电池电压的初始状态。
 * 返回哪些值：
 *   - ESP_OK: 芯片应答且 ID 正确
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未创建
 *   - ESP_ERR_NOT_FOUND: 0x34 无应答或芯片 ID 不是 0x4A
 *   - 其它: I2C 通信返回的错误码
 */
esp_err_t axp2101_init(void);

/**
 * @brief 查询 PMIC 是否已成功探测
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回 axp2101_init() 是否成功过。
 * 返回哪些值：
 *   - true: 寄存器读写可用
 *   - false: 未探测到 PMIC，调用方应降级
 */
bool axp2101_is_ready(void);

/**
 * @brief 读取 USB VBUS 是否有效
 *
 * @details
 * 传入参数：
 *   - out_present: [out] true 表示 VBUS good
 * 做哪些处理：读状态寄存器 0x00 的 bit5。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: out_present 为空
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 */
esp_err_t axp2101_is_usb_present(bool *out_present);

/**
 * @brief 查询电池是否在位
 *
 * @details
 * 传入参数：
 *   - out_present: [out] true 表示检测到电池
 * 做哪些处理：读状态寄存器 0x00 的 bit3。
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
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化或电池不在位
 *   - ESP_FAIL: 读到的百分比超出 0 - 100
 */
esp_err_t axp2101_get_battery_percent(uint8_t *out_percent);

/**
 * @brief 获取电池电压
 *
 * @details
 * 传入参数：
 *   - out_mv: [out] 电池电压（毫伏）
 * 做哪些处理：必要时打开电池电压 ADC（寄存器 0x30 bit0），
 *            然后读 0x34 / 0x35 组成 13 位 mV 值。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: out_mv 为空
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化或电池不在位
 */
esp_err_t axp2101_get_battery_voltage_mv(uint16_t *out_mv);

/**
 * @brief 查询 USB 插入状态与电池充电状态
 *
 * @details
 * 传入参数：
 *   - is_charging: [out] 是否处于充电状态
 *   - is_usb_plugged: [out] USB VBUS 是否有效
 * 做哪些处理：读状态寄存器 0x00 / 0x01；充电方向取 0x01 的 bits[6:5]。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: 任一输出指针为空
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 */
esp_err_t axp2101_get_power_status(bool *is_charging, bool *is_usb_plugged);

/**
 * @brief 控制指定电源轨输出状态及电压
 *
 * @details
 * 传入参数：
 *   - channel: [in] 电源轨编号；目前只支持 AXP2101_RAIL_DCDC1
 *   - voltage_mv: [in] 目标电压（毫伏）；传 0 表示不改变当前电压
 *   - enable: [in] 是否使能
 * 做哪些处理：
 *   - DCDC1 是本板 VCC3V3，向 ESP32、TCA9554、触摸与显示模块供电。
 *     **禁止关闭**：关闭等于整板断电，且本板没有 RESET 键。
 *   - 使能时按需写电压寄存器 0x82，并置 0x80 bit0。
 * 返回哪些值：
 *   - ESP_OK: 设置成功
 *   - ESP_ERR_INVALID_ARG: 电压不在 1500 - 3400 mV 或不是 100 mV 步进
 *   - ESP_ERR_NOT_SUPPORTED: channel 非 DCDC1，或试图关闭 DCDC1
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 */
esp_err_t axp2101_set_power_rail(uint8_t channel, uint16_t voltage_mv, bool enable);

/**
 * @brief 查询指定电源轨的使能状态与电压
 *
 * @details
 * 传入参数：
 *   - channel: [in] 电源轨编号；目前只支持 AXP2101_RAIL_DCDC1
 *   - out_enabled: [out] 是否使能
 *   - out_mv: [out] 当前电压（毫伏）
 * 做哪些处理：读 0x80 bit0 与 0x82 的低 5 位。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: 输出指针为空
 *   - ESP_ERR_NOT_SUPPORTED: channel 未确认
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 */
esp_err_t axp2101_get_power_rail(uint8_t channel, bool *out_enabled, uint16_t *out_mv);

/**
 * @brief 读取当前设置的恒流充电电流
 *
 * @details
 * 传入参数：
 *   - out_ma: [out] 充电电流（毫安）
 * 做哪些处理：读寄存器 0x62 的低 5 位，按 AXP2101 电流挡位表换算。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: 输出指针为空
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 *   - ESP_FAIL: 挡位超出已知表
 */
esp_err_t axp2101_get_charge_current_ma(uint16_t *out_ma);

/**
 * @brief 设置恒流充电电流
 *
 * @details
 * 传入参数：
 *   - ma: [in] 目标电流（毫安），必须是 AXP2101 支持的挡位
 * 做哪些处理：只改寄存器 0x62 的低 5 位，保留高 3 位。
 * @note 本函数不会被初始化流程调用。未知电池规格下不要盲写充电电流。
 * 返回哪些值：
 *   - ESP_OK: 写入成功
 *   - ESP_ERR_INVALID_ARG: ma 不是支持的挡位
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 */
esp_err_t axp2101_set_charge_current_ma(uint16_t ma);

/**
 * @brief 读取当前设置的充电截止电压
 *
 * @details
 * 传入参数：
 *   - out_mv: [out] 截止电压（毫伏）
 * 做哪些处理：读寄存器 0x64 的低 3 位，按 AXP2101 电压挡位表换算。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: 输出指针为空
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 *   - ESP_FAIL: 挡位为保留值
 */
esp_err_t axp2101_get_charge_voltage_mv(uint16_t *out_mv);

/**
 * @brief 设置充电截止电压
 *
 * @details
 * 传入参数：
 *   - mv: [in] 目标电压（毫伏），必须是 AXP2101 支持的挡位
 * 做哪些处理：只改寄存器 0x64 的低 3 位，保留高位。
 * @note 本函数不会被初始化流程调用。未知电池规格下不要盲写截止电压。
 * 返回哪些值：
 *   - ESP_OK: 写入成功
 *   - ESP_ERR_INVALID_ARG: mv 不是支持的挡位
 *   - ESP_ERR_INVALID_STATE: PMIC 未初始化
 */
esp_err_t axp2101_set_charge_voltage_mv(uint16_t mv);

#ifdef __cplusplus
}
#endif

#endif // AXP2101_H
