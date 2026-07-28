/**
 * @file LinuxMonitorService.h
 * @brief Linux 桌面伴侣状态监控服务接口
 */

#ifndef LINUX_MONITOR_SERVICE_H
#define LINUX_MONITOR_SERVICE_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float cpu_usage;
    float mem_usage;
    float temp_celsius;
} linux_sys_status_t;

esp_err_t linux_monitor_service_init(void);
esp_err_t linux_monitor_service_get_latest_status(linux_sys_status_t *status);

#ifdef __cplusplus
}
#endif

#endif // LINUX_MONITOR_SERVICE_H
