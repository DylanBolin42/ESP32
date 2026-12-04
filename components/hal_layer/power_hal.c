/**
 * @file power_hal.c
 * @brief 系统电源与睡眠 HAL 实现，对接 AXP2101 与板级深睡
 */

#include "hal_layer/power_hal.h"
#include "axp2101.h"
#include "board.h"
#include "esp_log.h"

static const char *TAG = "POWER_HAL";

esp_err_t power_hal_init(void) {
    if (axp2101_is_ready()) {
        bool usb = false;
        bool bat = false;
        (void)axp2101_is_usb_present(&usb);
        (void)axp2101_is_battery_present(&bat);
        ESP_LOGI(TAG, "电源 HAL 就绪（VBUS=%s，电池=%s）",
                 usb ? "有效" : "无", bat ? "在位" : "不在位");
    } else {
        ESP_LOGW(TAG, "PMIC 不可用：电池状态不可知，自动深睡已禁用");
    }
    return ESP_OK;
}

bool power_hal_pmic_ready(void) {
    return axp2101_is_ready();
}

esp_err_t power_hal_is_usb_present(bool *out_present) {
    return axp2101_is_usb_present(out_present);
}

esp_err_t power_hal_is_battery_present(bool *out_present) {
    return axp2101_is_battery_present(out_present);
}

esp_err_t power_hal_get_battery_percent(uint8_t *out_percent) {
    return axp2101_get_battery_percent(out_percent);
}

esp_err_t power_hal_enter_deep_sleep(void) {
    return board_sleep(BOARD_SLEEP_DEEP);
}
