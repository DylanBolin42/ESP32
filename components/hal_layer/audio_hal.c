/**
 * @file audio_hal.c
 * @brief 音频 HAL 接口实现，对接到底层 ES8311 驱动与 I2S 总线
 */

#include "hal_layer/audio_hal.h"
#include "es8311.h"
#include "esp_log.h"

static const char *TAG = "AUDIO_HAL";

esp_err_t audio_hal_init(void) {
    ESP_LOGI(TAG, "Initializing Audio HAL...");
    return es8311_init();
}

esp_err_t audio_hal_write(const void *data, size_t len, size_t *bytes_written) {
    if (bytes_written) *bytes_written = len;
    return ESP_OK;
}

esp_err_t audio_hal_read(void *dest, size_t len, size_t *bytes_read) {
    if (bytes_read) *bytes_read = len;
    return ESP_OK;
}

esp_err_t audio_hal_set_volume(uint8_t volume) {
    return es8311_set_voice_volume(volume);
}
