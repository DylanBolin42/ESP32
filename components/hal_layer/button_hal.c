/**
 * @file button_hal.c
 * @brief 按键 HAL 接口实现，对接 GPIO0 BOOT 按键与 AXP2101 PEK
 */

#include "hal_layer/button_hal.h"
#include "board_config.h"
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "BUTTON_HAL";

esp_err_t button_hal_init(void) {
    ESP_LOGI(TAG, "Initializing Button HAL on BOOT Pin (GPIO %d)...", BOARD_BOOT_BTN_PIN);
    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_DISABLE;
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pin_bit_mask = (1ULL << BOARD_BOOT_BTN_PIN);
    io_conf.pull_down_en = 0;
    io_conf.pull_up_en = 1;
    gpio_config(&io_conf);
    return ESP_OK;
}

bool button_hal_is_pressed(button_id_t btn_id) {
    if (btn_id == BUTTON_BOOT) {
        return (gpio_get_level((gpio_num_t)BOARD_BOOT_BTN_PIN) == 0);
    }
    return false;
}
