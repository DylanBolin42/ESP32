/**
 * @file storage_hal.h
 * @brief Flash/NVS/LittleFS 存储底层硬件抽象接口
 */

#ifndef STORAGE_HAL_H
#define STORAGE_HAL_H

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化存储 HAL 驱动
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：初始化 Flash 分区表、SPI Flash 控制器与 NVS 底层扇区。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t storage_hal_init(void);

#ifdef __cplusplus
}
#endif

#endif // STORAGE_HAL_H
