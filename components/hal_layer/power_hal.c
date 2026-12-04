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
        bool charging = false;
        bool usb = false;
        bool battery = false;
        (void)axp2101_get_power_status(&charging, &usb);
        (void)axp2101_is_battery_present(&battery);
        ESP_LOGI(TAG, "电源 HAL 就绪（USB=%s，电池%s，%s）",
                 usb ? "已插入" : "未插入", battery ? "在位" : "不在位",
                 charging ? "充电中" : "未充电");
    } else {
        ESP_LOGW(TAG, "PMIC 不可用：电池状态不可知，自动深睡已禁用");
    }
    return ESP_OK;
}

bool power_hal_pmic_ready(void) {
    return axp2101_is_ready();
}

esp_err_t power_hal_is_usb_present(bool *out_present) {
    if (out_present == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bool charging = false;
    return axp2101_get_power_status(&charging, out_present);
}

esp_err_t power_hal_enter_deep_sleep(void) {
    return board_sleep(BOARD_SLEEP_DEEP);
}

uint32_t power_hal_deep_wake_count(void) {
    return board_deep_wake_count();
}
