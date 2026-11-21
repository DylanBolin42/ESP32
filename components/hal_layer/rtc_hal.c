/**
 * @file rtc_hal.c
 * @brief RTC HAL 接口实现，对接 PCF85063 芯片驱动
 */

#include "hal_layer/rtc_hal.h"
#include "pcf85063.h"
#include "esp_log.h"

static const char *TAG = "RTC_HAL";

esp_err_t rtc_hal_init(void) {
    ESP_LOGI(TAG, "正在初始化 RTC HAL...");
    return pcf85063_init();
}

esp_err_t rtc_hal_get_time(rtc_time_t *time) {
    return pcf85063_read_time(time);
}

esp_err_t rtc_hal_set_time(const rtc_time_t *time) {
    return pcf85063_write_time(time);
}

esp_err_t rtc_hal_get_time_checked(rtc_time_t *time, bool *oscillator_stopped) {
    return pcf85063_read_time_checked(time, oscillator_stopped);
}

bool rtc_hal_is_ready(void) {
    return pcf85063_is_ready();
}
