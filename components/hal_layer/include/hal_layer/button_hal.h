/**
 * @file button_hal.h
 * @brief 按键硬件抽象层接口 (BOOT / Power 按键)
 */

#ifndef BUTTON_HAL_H
#define BUTTON_HAL_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BUTTON_BOOT = 0,    /**< BOOT 按键 */
    BUTTON_POWER = 1,   /**< Power 按键 (通过 PMIC 或 GPIO 接入) */
} button_id_t;

/**
 * @brief 初始化按键 HAL 驱动
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：配置 GPIO 中断及防抖定时器。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t button_hal_init(void);

/**
 * @brief 查询按键当前物理按下状态
 * 
 * @details
 * 传入参数：
 *   - btn_id: [in] 目标按键枚举标识
 * 做哪些处理：读取硬件电平或寄存器位判断是否按下。
 * 返回哪些值：
 *   - true: 按键处于按下状态
 *   - false: 按键处于释放状态
 */
bool button_hal_is_pressed(button_id_t btn_id);

/**
 * @brief 临时把指定 GPIO 配成输入并读一次电平（板级定位用）
 *
 * @details
 * 传入参数：
 *   - pin: [in] GPIO 编号
 *   - out_low: [out] true 表示读到低电平（按键类信号通常低电平有效）
 * 做哪些处理：把引脚配成带上拉的输入后读一次电平。
 *
 * 这个函数存在的理由：本仓库的 board_config.h 与 Waveshare 官方引脚表对不上
 * （例如 I2C 官方为 GPIO15/14，而本仓库写的是 3/4），因此"某个信号到底接在
 * 哪根引脚上"不能靠查表确定，只能实测。它**会覆盖该引脚原有的复用配置**，
 * 属于 bring-up 工具，正常运行路径不应调用。
 *
 * 会拒绝若干危险引脚：19/20（原生 USB）、26–37（SPI flash / PSRAM）、
 * 43/44（UART0）。对它们返回 ESP_ERR_INVALID_ARG，而不是把系统搞挂。
 * 返回哪些值：
 *   - ESP_OK: 读取成功，out_low 有效
 *   - ESP_ERR_INVALID_ARG: 引脚编号不在允许探测的范围内
 */
esp_err_t button_hal_probe_pin(int pin, bool *out_low);

#ifdef __cplusplus
}
#endif

#endif // BUTTON_HAL_H
