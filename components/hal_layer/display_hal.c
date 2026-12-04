/**
 * @file display_hal.c
 * @brief 显示 HAL 接口实现，对接到底层 AMOLED 面板驱动
 */

#include "hal_layer/display_hal.h"
#include "amoled_panel.h"
#include "esp_log.h"

static const char *TAG = "DISPLAY_HAL";

esp_err_t display_hal_init(void) {
    ESP_LOGI(TAG, "正在初始化显示 HAL...");
    return amoled_panel_init();
}

esp_err_t display_hal_flush(const display_area_t *area, const uint16_t *color_map) {
    return amoled_panel_flush_area(area, color_map);
}

esp_err_t display_hal_fill(uint16_t color) {
    return amoled_panel_fill(color);
}

esp_err_t display_hal_set_brightness(uint8_t level) {
    return amoled_panel_set_brightness(level);
}

esp_err_t display_hal_set_power(bool on) {
    return amoled_panel_set_power(on);
}
