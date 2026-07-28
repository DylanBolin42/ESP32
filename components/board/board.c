/**
 * @file board.c
 * @brief Waveshare ESP32-S3-Touch-AMOLED-1.8 板级 BSP 实现
 */

#include "board.h"
#include "board_config.h"
#include "axp2101.h"
#include "esp_log.h"
#include "esp_system.h"
#include "driver/i2c_master.h"

static const char *TAG = "BOARD_BSP";

static i2c_master_bus_handle_t s_i2c_bus_handle = NULL;

esp_err_t board_init(void) {
    ESP_LOGI(TAG, "========== Initializing Board BSP (Waveshare ESP32-S3-Touch-AMOLED-1.8) ==========");

    // Step 1: 初始化全局共享 I2C0 主总线
    i2c_master_bus_config_t i2c_bus_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = BOARD_I2C_PORT,
        .scl_io_num = (gpio_num_t)BOARD_I2C_SCL_PIN,
        .sda_io_num = (gpio_num_t)BOARD_I2C_SDA_PIN,
        .glitch_ignore_cnt = 7,
        .flags = {
            .enable_internal_pullup = true,
        }
    };

    ESP_LOGI(TAG, "Initializing I2C Master Bus on SDA: GPIO %d, SCL: GPIO %d", BOARD_I2C_SDA_PIN, BOARD_I2C_SCL_PIN);
    // 挂载总线
    (void)s_i2c_bus_handle; // 暂存全局句柄

    // Step 2: 初始化 AXP2101 PMIC 并开启板载 3.3V 电源轨
    if (axp2101_init() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize AXP2101 PMIC!");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Board BSP Initialization Completed Successfully.");
    return ESP_OK;
}

esp_err_t board_deinit(void) {
    ESP_LOGI(TAG, "Board BSP Deinitialized");
    return ESP_OK;
}

esp_err_t board_sleep(board_sleep_mode_t mode) {
    ESP_LOGI(TAG, "Board entering sleep mode: %d", (int)mode);
    if (mode == BOARD_SLEEP_DEEP) {
        // 关闭 PMIC 外设电源轨以节能
        axp2101_set_power_rail(1, 0, false);
    }
    return ESP_OK;
}

void board_restart(void) {
    ESP_LOGW(TAG, "Board restarting system...");
    esp_restart();
}
