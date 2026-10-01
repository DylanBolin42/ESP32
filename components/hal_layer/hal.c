/**
 * @file hal.c
 * @brief HAL 统一初始化接口实现
 */

#include "hal_layer/hal.h"
#include "esp_log.h"

static const char *TAG = "HAL_COMMON";

esp_err_t hal_init_all(void) {
    ESP_LOGI(TAG, "========== Initializing All Hardware Abstraction Layers ==========");

    if (display_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "Display HAL init failed!");
        return ESP_FAIL;
    }

    if (audio_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "Audio HAL init failed!");
        return ESP_FAIL;
    }

    if (button_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "Button HAL init failed!");
        return ESP_FAIL;
    }

    if (rtc_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "RTC HAL init failed!");
        return ESP_FAIL;
    }

    if (battery_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "Battery HAL init failed!");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "All HAL interfaces initialized successfully.");
    return ESP_OK;
}
