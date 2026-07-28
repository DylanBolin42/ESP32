/**
 * @file NetworkService.h
 * @brief 网络连接 (WiFi/BLE/Socket) 服务接口
 */

#ifndef NETWORK_SERVICE_H
#define NETWORK_SERVICE_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t network_service_init(void);
esp_err_t network_service_connect_wifi(const char *ssid, const char *password);
bool network_service_is_connected(void);

#ifdef __cplusplus
}
#endif

#endif // NETWORK_SERVICE_H
