/**
 * @file usb_hal.h
 * @brief USB OTG 控制器硬件抽象层接口
 */

#ifndef USB_HAL_H
#define USB_HAL_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 USB OTG 物理控制器抽象
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：配置 USB D+/D- 引脚及底层 USB OTG 硬件控制器 PHY。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t usb_hal_init(void);

#ifdef __cplusplus
}
#endif

#endif // USB_HAL_H
