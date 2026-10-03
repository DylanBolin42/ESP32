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

    esp_err_t err = gpio_config(&io_conf);
    if (err != ESP_OK) {
        /* 此前这里没检查返回值：配置失败会表现为"按键永远读不到按下"，
           与"用户没按"无法区分，是本次 bring-up 上真实踩到的坑。 */
        ESP_LOGE(TAG, "配置 BOOT 按键 GPIO%d 失败: %s",
                 BOARD_BOOT_BTN_PIN, esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "BOOT 按键就绪，当前电平 %d（低电平为按下）",
             gpio_get_level((gpio_num_t)BOARD_BOOT_BTN_PIN));
    return ESP_OK;
}

bool button_hal_is_pressed(button_id_t btn_id) {
    if (btn_id == BUTTON_BOOT) {
        return (gpio_get_level((gpio_num_t)BOARD_BOOT_BTN_PIN) == 0);
    }
    return false;
}

/**
 * @brief 判断某引脚是否允许被探测
 * @details 拒绝探测会打断系统正常运行的引脚。
 */
static bool pin_probe_allowed(int pin) {
    if (pin < 0 || pin > 48) return false;
    /* 19/20：原生 USB（GPIO19/20）——探测会打断当前正在使用的串口控制台 */
    if (pin == 19 || pin == 20) return false;
    /* 26–37：SPI0/1 接的是片内 flash 与 PSRAM，动它们会直接把芯片带崩 */
    if (pin >= 26 && pin <= 37) return false;
    /* 43/44：UART0，切 USB 控制台后是唯一的救生索，别去碰 */
    if (pin == 43 || pin == 44) return false;
    return true;
}

esp_err_t button_hal_probe_pin(int pin, bool *out_low) {
    if (!out_low || !pin_probe_allowed(pin)) {
        return ESP_ERR_INVALID_ARG;
    }

    gpio_config_t io_conf = {};
    io_conf.intr_type    = GPIO_INTR_DISABLE;
    io_conf.mode         = GPIO_MODE_INPUT;
    io_conf.pin_bit_mask = (1ULL << pin);
    io_conf.pull_down_en = 0;
    io_conf.pull_up_en   = 1;

    esp_err_t err = gpio_config(&io_conf);
    if (err != ESP_OK) {
        return err;
    }

    *out_low = (gpio_get_level((gpio_num_t)pin) == 0);
    return ESP_OK;
}
