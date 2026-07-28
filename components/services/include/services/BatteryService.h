/**
 * @file BatteryService.h
 * @brief 电池与电源管理服务接口
 */

#ifndef BATTERY_SERVICE_H
#define BATTERY_SERVICE_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t battery_service_init(void);
esp_err_t battery_service_get_info(uint8_t *percent, bool *is_charging);

#ifdef __cplusplus
}
#endif

#endif // BATTERY_SERVICE_H
