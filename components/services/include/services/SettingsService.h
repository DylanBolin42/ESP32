/**
 * @file SettingsService.h
 * @brief 系统配置参数存储服务
 * @details 支持 JSON 格式序列化，底座可接 NVS 或 LittleFS
 */

#ifndef SETTINGS_SERVICE_H
#define SETTINGS_SERVICE_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t settings_service_init(void);
esp_err_t settings_service_get_string(const char *key, char *out_buf, size_t buf_len);
esp_err_t settings_service_set_string(const char *key, const char *value);

#ifdef __cplusplus
}
#endif

#endif // SETTINGS_SERVICE_H
