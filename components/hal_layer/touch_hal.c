/**
 * @file touch_hal.c
 * @brief 触摸输入 HAL 实现，对接到底层触摸控制器驱动
 */

#include "hal_layer/touch_hal.h"
#include "touch_panel.h"
#include "esp_log.h"

static const char *TAG = "TOUCH_HAL";

esp_err_t touch_hal_init(void) {
    ESP_LOGI(TAG, "Initializing Touch HAL...");
    return touch_panel_init();
}

esp_err_t touch_hal_read(touch_point_t *point) {
    return touch_panel_read(point);
}
