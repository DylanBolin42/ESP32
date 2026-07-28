/**
 * @file DisplayService.h
 * @brief 显示服务接口
 */

#ifndef DISPLAY_SERVICE_H
#define DISPLAY_SERVICE_H

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t display_service_init(void);
esp_err_t display_service_set_brightness(uint8_t level);

#ifdef __cplusplus
}
#endif

#endif // DISPLAY_SERVICE_H
