/**
 * @file battery_hal.c
 * @brief PMIC / 电池 HAL 接口实现，对接 AXP2101 芯片驱动
 */

#include "hal_layer/battery_hal.h"
#include "axp2101.h"
#include "esp_log.h"

static const char *TAG = "BATTERY_HAL";

esp_err_t battery_hal_init(void) {
    ESP_LOGI(TAG, "Initializing Battery HAL...");
    return ESP_OK;
}

esp_err_t battery_hal_get_percentage(uint8_t *percentage) {
    return axp2101_get_battery_percent(percentage);
}

esp_err_t battery_hal_get_status(bool *is_charging, bool *is_usb_plugged) {
    return axp2101_get_power_status(is_charging, is_usb_plugged);
}
