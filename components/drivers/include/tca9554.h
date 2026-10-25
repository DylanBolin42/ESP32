/**
 * @file tca9554.h
 * @brief TCA9554 I2C 8 路 IO 扩展器驱动头文件
 */

#ifndef TCA9554_H
#define TCA9554_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 扩展器在板级 I2C 总线上的 7 位地址 */
#define TCA9554_I2C_ADDRESS     0x20

/**
 * @brief 初始化 TCA9554 并释放板上受它控制的外设
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 把 0/1/2 号脚配置为输出（其余脚保持原状）；
 *   2. 三脚同时拉低 20 ms，再同时拉高。
 * 为什么要有这一步：触摸控制器（以及显示）的复位/供电由这三根线控制，
 *            不拉高时触摸芯片在 I2C 上根本不应答——实测扫描不到任何地址。
 *            厂商触摸示例的顺序是「扩展器 → 触摸 → 显示」，这里照做。
 * 返回哪些值：
 *   - ESP_OK: 扩展器就绪
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未创建
 *   - 其它: I2C 读写失败的错误码
 */
esp_err_t tca9554_init(void);

/**
 * @brief 设置扩展器某个输出脚的电平
 *
 * @details
 * 传入参数：
 *   - pin: [in] 引脚号 0-7
 *   - high: [in] true 为高电平，false 为低电平
 * 做哪些处理：读回输出寄存器、改写对应位、写回，不影响其它脚。
 * 返回哪些值：
 *   - ESP_OK: 设置成功
 *   - ESP_ERR_INVALID_STATE: 扩展器尚未初始化
 *   - ESP_ERR_INVALID_ARG: 引脚号越界
 *   - 其它: I2C 读写失败的错误码
 */
esp_err_t tca9554_set_pin(uint8_t pin, bool high);

#ifdef __cplusplus
}
#endif

#endif // TCA9554_H
