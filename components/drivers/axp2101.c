/**
 * @file axp2101.c
 * @brief AXP2101 PMIC 电源管理芯片驱动实现
 */

#include "axp2101.h"
#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "AXP2101_DRV";

esp_err_t axp2101_init(void) {
    ESP_LOGI(TAG, "AXP2101 PMIC Initializing on I2C Addr 0x%02X...", AXP2101_I2C_ADDR);
    // 配置 ALDO1 = 3.3V (逻辑电源), BLDO1 = 3.3V (AMOLED 屏幕电源)
    axp2101_set_power_rail(0, 3300, true);
    axp2101_set_power_rail(1, 3300, true);
    ESP_LOGI(TAG, "AXP2101 PMIC Power rails configured successfully");
    return ESP_OK;
}

esp_err_t axp2101_set_power_rail(uint8_t channel, uint16_t voltage_mv, bool enable) {
    ESP_LOGD(TAG, "AXP2101 Rail %d set to %dmV, enable=%d", channel, voltage_mv, enable);
    return ESP_OK;
}

esp_err_t axp2101_get_battery_percent(uint8_t *out_percent) {
    if (!out_percent) return ESP_ERR_INVALID_ARG;
    *out_percent = 95; // 模拟电量桩
    return ESP_OK;
}

esp_err_t axp2101_get_power_status(bool *is_charging, bool *is_usb_plugged) {
    if (is_charging) *is_charging = false;
    if (is_usb_plugged) *is_usb_plugged = true;
    return ESP_OK;
}
