/**
 * @file amoled_sh8601.c
 * @brief AMOLED (SH8601) 显示驱动实现
 */

#include "amoled_sh8601.h"
#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "AMOLED_DRV";

esp_err_t amoled_sh8601_init(void) {
    ESP_LOGI(TAG, "AMOLED SH8601 Initializing over QSPI (Res: %dx%d)...", BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    // 配置 RST, CS, PCLK, D0-D3 管脚
    amoled_sh8601_set_brightness(80);
    return ESP_OK;
}

esp_err_t amoled_sh8601_flush_area(const display_area_t *area, const uint16_t *color_map) {
    if (!area || !color_map) return ESP_ERR_INVALID_ARG;
    ESP_LOGD(TAG, "AMOLED Flush Area: [%d,%d] to [%d,%d]", area->x1, area->y1, area->x2, area->y2);
    return ESP_OK;
}

esp_err_t amoled_sh8601_set_brightness(uint8_t brightness) {
    ESP_LOGD(TAG, "AMOLED Brightness set to %d%%", brightness);
    return ESP_OK;
}
