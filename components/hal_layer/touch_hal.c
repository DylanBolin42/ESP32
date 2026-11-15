/**
 * @file touch_hal.c
 * @brief 触摸输入 HAL 实现，对接到底层触摸控制器驱动
 */

#include "hal_layer/touch_hal.h"
#include "touch_panel.h"
#include "esp_log.h"

static const char *TAG = "TOUCH_HAL";

/* 最近一次成功读数。触摸控制器每帧只应被读一次（I2C 访问有成本），
   手势识别与 LVGL 输入设备共用这份缓存。只在主任务读写。 */
static touch_point_t s_last_point;
static bool          s_last_valid;

esp_err_t touch_hal_init(void) {
    ESP_LOGI(TAG, "正在初始化触摸 HAL...");
    return touch_panel_init();
}

esp_err_t touch_hal_read(touch_point_t *point) {
    if (point == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = touch_panel_read(point);
    if (err == ESP_OK) {
        s_last_point = *point;
        s_last_valid = true;
    }
    return err;
}

esp_err_t touch_hal_last(touch_point_t *point) {
    if (point == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_last_valid) {
        return ESP_ERR_INVALID_STATE;
    }
    *point = s_last_point;
    return ESP_OK;
}
