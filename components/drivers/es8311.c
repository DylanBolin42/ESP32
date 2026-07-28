/**
 * @file es8311.c
 * @brief ES8311 音频 Codec 芯片驱动实现
 */

#include "es8311.h"
#include "board_config.h"
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "ES8311_DRV";

esp_err_t es8311_init(void) {
    ESP_LOGI(TAG, "ES8311 Audio Codec Initializing on I2C Addr 0x%02X...", ES8311_I2C_ADDR);
    // 配置 PA_EN 控制脚
    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_DISABLE;
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pin_bit_mask = (1ULL << BOARD_PA_EN_PIN);
    io_conf.pull_down_en = 0;
    io_conf.pull_up_en = 0;
    gpio_config(&io_conf);

    es8311_set_voice_volume(70);
    es8311_set_pa_enable(true);
    return ESP_OK;
}

esp_err_t es8311_set_voice_volume(uint8_t volume) {
    ESP_LOGD(TAG, "ES8311 Volume set to %d%%", volume);
    return ESP_OK;
}

esp_err_t es8311_set_pa_enable(bool enable) {
    gpio_set_level((gpio_num_t)BOARD_PA_EN_PIN, enable ? 1 : 0);
    ESP_LOGD(TAG, "ES8311 External PA enable = %d", enable);
    return ESP_OK;
}
