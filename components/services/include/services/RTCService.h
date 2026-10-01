/**
 * @file RTCService.h
 * @brief 时钟与时间管理服务接口
 */

#ifndef RTC_SERVICE_H
#define RTC_SERVICE_H

#include "esp_err.h"
#include "hal_layer/rtc_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t rtc_service_init(void);
esp_err_t rtc_service_get_datetime(rtc_time_t *datetime);

#ifdef __cplusplus
}
#endif

#endif // RTC_SERVICE_H
