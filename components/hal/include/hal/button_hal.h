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

#ifdef __cplusplus
}
#endif

#endif // BUTTON_HAL_H
