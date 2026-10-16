/**
 * @file display_hal.c
 * @brief 显示 HAL 接口实现，对接到底层 amoled_sh8601 芯片驱动
 */

#include "hal_layer/display_hal.h"
#include "amoled_sh8601.h"
#include "esp_log.h"

static const char *TAG = "DISPLAY_HAL";

esp_err_t display_hal_init(void) {
    ESP_LOGI(TAG, "Initializing Display HAL...");
    return amoled_sh8601_init();
}

esp_err_t display_hal_flush(const display_area_t *area, const uint16_t *color_map) {
    return amoled_sh8601_flush_area(area, color_map);
}

esp_err_t display_hal_set_brightness(uint8_t level) {
    return amoled_sh8601_set_brightness(level);
}
