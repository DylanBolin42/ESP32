/**
 * @file OTAService.h
 * @brief 固件固件空中升级服务接口
 */

#ifndef OTA_SERVICE_H
#define OTA_SERVICE_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ota_service_init(void);
esp_err_t ota_service_start_check(const char *update_url);

#ifdef __cplusplus
}
#endif

#endif // OTA_SERVICE_H
